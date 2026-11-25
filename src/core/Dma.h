#pragma once
#include <Windows.h>
#include <winternl.h>
#include <memory>
#include <vmmdll.h>
#include <map>
#include <mutex>
#include <atomic>
#include <chrono>
#include <thread>
#include <condition_variable>
#include "core/Reader.h"
namespace Dma {
inline VMM_HANDLE vmm{};
inline DWORD pid{};
inline std::mutex transferMutex;
inline std::condition_variable transferReady;
inline std::atomic<unsigned> motionWaiting{};
// Slow non-motion execute telemetry (2026-11-18): ~190 ms motion stalls kept
// firing after discovery chunking, so the holder of transferMutex needs to
// identify itself. Each worker sets transferThreadName; the overlay installs
// slowExecuteReport to Log any execute over 50 ms with owner + page count.
// slowHoldReport times fn() inside EVERY Transfer (2026-11-18): the bench
// proved lone executes cost 0-1 ms, so any multi-ms hold under the overlay
// is contention, and this names the thread doing it.
inline thread_local const char* transferThreadName="?";
inline void (*slowExecuteReport)(double ms,int pages,const char* owner)=nullptr;
inline void (*slowHoldReport)(double ms,bool motion,const char* owner)=nullptr;
template<class Fn> void Transfer(bool motion,Fn&& fn) {
    if(motion)motionWaiting.fetch_add(1);
    std::unique_lock lock(transferMutex);
    if(!motion)transferReady.wait(lock,[]{return motionWaiting.load()==0;});
    struct Release {
        bool motion;std::unique_lock<std::mutex>& lock;
        ~Release(){if(motion)motionWaiting.fetch_sub(1);lock.unlock();transferReady.notify_all();}
    } release{motion,lock};
    const auto begin=std::chrono::steady_clock::now();
    fn();
    const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    if(ms>50.&&slowHoldReport)slowHoldReport(ms,motion,transferThreadName);
}
// Non-blocking motion-priority Transfer for the render thread: runs fn() only
// if the device lock is free right now and returns whether it ran. A busy
// device (the motion scatter, several ms) must not push a frame past vsync;
// the caller skips this read instead. Same slow-hold reporting and release
// notification as Transfer.
template<class Fn> bool TryTransfer(Fn&& fn) {
    std::unique_lock lock(transferMutex,std::try_to_lock);
    if(!lock.owns_lock())return false;
    struct Release {
        std::unique_lock<std::mutex>& lock;
        ~Release(){lock.unlock();transferReady.notify_all();}
    } release{lock};
    const auto begin=std::chrono::steady_clock::now();
    fn();
    const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    if(ms>50.&&slowHoldReport)slowHoldReport(ms,true,transferThreadName);
    return true;
}
	// Per-frame page cache batches known actor fields through one scatter transfer.
	// Pages are discarded every frame; failed/partial transfers are never reused.
	class FrameMemory {
		struct Page { std::array<std::uint8_t, 4096> bytes{}; DWORD read{}; };
		VMMDLL_SCATTER_HANDLE handle = VMMDLL_Scatter_Initialize(vmm,pid,VMMDLL_FLAG_NOCACHE);
		std::unordered_map<std::uint64_t, std::unique_ptr<Page>> pages;
	public:
		~FrameMemory() { if (handle) VMMDLL_Scatter_CloseHandle(handle); }
		void Clear() { pages.clear(); }

		void Prefetch(const std::vector<Wardogs::Reader::Range>& ranges) {
			if (!handle) return;
			bool prepared = false;
			int batchPages = 0;
			auto flush = [&] {
				if (prepared) {
					const auto begin=std::chrono::steady_clock::now();
					Transfer(false, [&] { VMMDLL_Scatter_ExecuteRead(handle); });
					const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
					if(ms>50.&&slowExecuteReport)slowExecuteReport(ms,batchPages,transferThreadName);
					// The local page cache is scoped to this capture. VMMDLL's cache
					// must not carry dynamic actor data into the next capture.
					VMMDLL_Scatter_Clear(handle, pid, VMMDLL_FLAG_NOCACHE);
				}
				prepared = false;
				batchPages = 0;
			};
			for (auto range : ranges) {
				if (!Wardogs::Pointer(range.address) || range.size == 0 || range.size > 1024 * 1024) continue;
				auto last = (range.address + range.size - 1) & ~0xFFFULL;
				for (auto address = range.address & ~0xFFFULL; address <= last; address += 4096) {
					if (pages.contains(address)) continue;
					auto page = std::make_unique<Page>();
					if (VMMDLL_Scatter_PrepareEx(handle, address, 4096, page->bytes.data(), &page->read)) prepared = true;
					pages.emplace(address, std::move(page));
					// Bound each discovery transfer so waiting motion can run between batches.
					// 16->4 pages (2026-11-18): a fresh page costs a page-table walk,
					// so a 16-page cold chunk held the device ~190 ms and stalled the
					// motion loop once per ~11 s discovery cycle. At 4 pages the
					// worst-case collision is ~50 ms — inside the interpolation
					// buffer. Discovery wall-clock grows slightly; its 10 s cooldown
					// has the room.
					if (++batchPages >= 4) flush();
				}
			}
			flush();
		}

		bool Read(std::uint64_t address, void* destination, std::size_t length) {
			if (!Wardogs::Pointer(address) || length == 0 || length > 1024 * 1024) return false;
			// Fast path: when every required page is already cached complete, skip
			// the prefetch entirely — no range vector, no scatter-handle round trip.
			bool cached = true;
			for (auto current = address & ~0xFFFULL, last = (address + length - 1) & ~0xFFFULL; current <= last; current += 4096) {
				auto it = pages.find(current);
				if (it == pages.end() || it->second->read != 4096) { cached = false; break; }
			}
			if (!cached) Prefetch({{address, length}});
			auto* output = static_cast<std::uint8_t*>(destination);
			std::size_t copied = 0;
			while (copied < length) {
				auto current = address + copied, base = current & ~0xFFFULL;
				auto it = pages.find(base);
				auto amount = std::min(length - copied, std::size_t(4096 - (current - base)));
				// A page that was not prepared or did not fill completely is a
				// soft miss. Return false instead of issuing a blocking
				// synchronous DMA read on a possibly saturated device; the caller
				// already marked this actor unread and will retry next frame.
				if (it == pages.end() || it->second->read != 4096) {
					return false;
				}
				std::memcpy(output + copied, it->second->bytes.data() + (current - base), amount);
				copied += amount;
			}
			return true;
		}
	};
	class MotionMemory {
		struct Block { std::vector<std::uint8_t> bytes; DWORD read{}; };
		VMMDLL_SCATTER_HANDLE handle = VMMDLL_Scatter_Initialize(vmm,pid,VMMDLL_FLAG_NOCACHE);
		std::map<std::uint64_t, std::unique_ptr<Block>> blocks;
	public:
		int batches{}, failures{}, requests{}, descriptors{}, transferFailures{};
        double waitMs{},transferMs{};
        // Steady-clock seconds (as Seconds()) at the midpoint of the last
        // VMMDLL_Scatter_ExecuteRead: roots are sampled during the scatter,
        // so the midpoint has no batch-size-dependent bias (the end would lag
        // by ~transferMs/2). 0 until a batch executes.
        double sampledAt{};
        // Steady-clock seconds when that ExecuteRead returned: every value in
        // the batch was read by then (the game-clock mapping needs an upper bound).
        double finishedAt{};
        // Game clock sandwich (2026-11-24): when clockAddress is set, the game
        // world clock is read just before and just after the scatter, inside
        // the same device lock. Equal values mean every field in the batch
        // came from that one game frame; different values mean the batch
        // spanned a frame change. 0 when unread. clockReadAt: steady-clock
        // seconds after the second read (an upper bound for the clock mapping).
        std::uint64_t clockAddress{};
        double clockBefore{},clockAfter{},clockReadAt{};
		std::size_t bytes{};
		~MotionMemory() { if (handle) VMMDLL_Scatter_CloseHandle(handle); }
		void Clear() { blocks.clear(); batches = failures = requests = descriptors = transferFailures = 0; bytes = 0; waitMs=transferMs=sampledAt=finishedAt=0; clockBefore=clockAfter=clockReadAt=0; }

		void Prefetch(std::vector<Wardogs::Reader::Range> ranges) {
			if (!handle) { ++failures; ++transferFailures; return; }
			requests += static_cast<int>(ranges.size());
			std::sort(ranges.begin(), ranges.end(), [](auto a, auto b) { return a.address < b.address; });
			std::vector<Wardogs::Reader::Range> merged;
			for (auto range : ranges) {
				if (!Wardogs::Pointer(range.address) || !range.size || range.size > 1024 * 1024) continue;
				const auto previousEnd = merged.empty() ? 0 : merged.back().address + merged.back().size;
				const bool overlaps = !merged.empty() && range.address <= previousEnd;
				const bool nearby = !merged.empty() && range.address > previousEnd && range.address - previousEnd <= 192 &&
					(range.address >> 12) == (merged.back().address >> 12) && range.address + range.size - merged.back().address <= 4096;
				if (overlaps || nearby) {
					auto& last = merged.back();
					last.size = std::max(last.address + last.size, range.address + range.size) - last.address;
				} else {
					merged.push_back(range);
				}
			}
			descriptors += static_cast<int>(merged.size());
			bool prepared = false;
			for (auto range : merged) {
				auto block = std::make_unique<Block>();
				block->bytes.resize(range.size);
				if (VMMDLL_Scatter_PrepareEx(handle, range.address, DWORD(range.size), block->bytes.data(), &block->read)) prepared = true;
				else ++failures;
				bytes += range.size;
				blocks[range.address] = std::move(block);
			}
			if (prepared) {
                ++batches;
                const auto waiting=std::chrono::steady_clock::now();
                Transfer(true,[&] {
                    auto clock=[&](double& value){
                        DWORD got=0;value=0;
                        if(!VMMDLL_MemReadEx(vmm,pid,clockAddress,reinterpret_cast<PBYTE>(&value),sizeof(value),&got,VMMDLL_FLAG_NOCACHE)||got!=sizeof(value)||!std::isfinite(value))value=0;
                    };
                    if(Wardogs::Pointer(clockAddress))clock(clockBefore);
                    const auto begin=std::chrono::steady_clock::now();
                    waitMs+=std::chrono::duration<double,std::milli>(begin-waiting).count();
                    if(!VMMDLL_Scatter_ExecuteRead(handle)){++failures;++transferFailures;}
                    const auto end=std::chrono::steady_clock::now();
                    if(Wardogs::Pointer(clockAddress)){
                        clock(clockAfter);
                        clockReadAt=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    }
                    sampledAt=std::chrono::duration<double>((begin+(end-begin)/2).time_since_epoch()).count();
                    finishedAt=std::chrono::duration<double>(end.time_since_epoch()).count();
                    transferMs+=std::chrono::duration<double,std::milli>(end-begin).count();
                });
            }
			// A stable page address does not mean stable contents: transforms,
			// camera and vitality tags must be fresh on every scatter phase.
			VMMDLL_Scatter_Clear(handle, pid, VMMDLL_FLAG_NOCACHE);
		}

		bool Read(std::uint64_t address, void* destination, std::size_t size) {
			auto it = blocks.upper_bound(address);
			// Nested blocks: a later prefetch batch can place a small block (e.g.
			// the bleedout byte at pawn+0x829) inside an earlier larger one (the
			// merged health pair at pawn+0x81C..0x834). upper_bound then lands on
			// the inner block and reads belonging to the outer one fail. Blocks
			// are page-bounded, so any container starts within the same 4 KB
			// window — walk back until a block actually contains the address.
			while (it != blocks.begin()) {
				--it;
				const auto& block = *it->second;
				const auto offset = address - it->first;
				if (offset > 4096 + 1024) break; // outside any plausible container
				if (offset > block.bytes.size() || size > block.bytes.size() - offset || block.read != block.bytes.size()) continue;
				std::memcpy(destination, block.bytes.data() + offset, size);
				return true;
			}
			++failures; return false;
		}
	};

}
