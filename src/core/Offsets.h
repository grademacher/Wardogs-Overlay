#pragma once
#include <cstdint>
// Wardogs build 516586. Native pose layouts remain runtime-validated.
namespace Wardogs::Offsets {
    inline constexpr std::uint64_t PlayerInventory=0x758;
    inline constexpr std::uint64_t InventoryHeldItem=0x8E0;
    inline constexpr std::uint64_t HeldItemId=0x328; // ABHItem.ItemId, SDK 516586
    // Throw ability (B_Action_ThrowExplosive_C), found through the pawn's
    // BHActionSystemComponent; live 2026-12-15 via WardogsTools --watch-cook
    // (reflection offsets). The cook timer handle is set when the cook starts;
    // the fuse (double, 4.0 for the frag) is set from the press to the reset.
    inline constexpr std::uint64_t ThrowAbilityCookTimer=0x1C8;
    inline constexpr std::uint64_t ThrowAbilityFuse=0x1D0;

    // Replicated FString on AWDPlayerState, alongside OnRep_PublicName.
    inline constexpr std::uint64_t PlayerPublicName = 0x0430;
    inline constexpr std::uint64_t PlayerName = 0x0350; // SDK 516586: APlayerState.PlayerNamePrivate (FString)
    inline constexpr std::uint64_t PlayerStateLifeTag = 0x6C4; // live-verified 2026-11-15: ids decode to State.Player.Vitality.Alive/Critical/Dead (0x21E69/0x21E5E/0x21E64 this build) and flip exactly at down/death (was 0x674 pre-season)
    inline constexpr bool CurrentHealthVerified = true; // live-verified 2026-11-13 via --watch-health: 0->100 at spawn, 100->0 exactly when the bleedout byte flipped to downed
    inline constexpr std::uint64_t VitalityCurrent = 0x0174; // live-verified 2026-11-13 via --watch-health (UWDVitalityComponent current health)
    inline constexpr std::uint64_t VitalityMax = 0x0130; // live-verified 2026-11-13: stable 100.0 while current moved; +0x12C is an identical-looking alternate if max ever misbehaves (SDK's 0x0134 now holds 10.0, not max health)
    inline constexpr std::uint64_t GNames = 0x0D17CD40; // live-verified 2026-12-10 via --find-anchors after a game update (was 0x0D14DD40; +0x2F000 slide). 2026-11-26: was 0x0D13DE40, +0xFF00 slide. 109/256 sampled names resolve.
    inline constexpr std::uint64_t GWorld = 0x0D3DBD08; // live-verified 2026-12-10 in the firing range via --find-anchors (controller chain verified); game update applied uniform +0x2F000 slide (was 0x0D3ACD08; 2026-11-26 +0xFF00 from 0x0D39CE08). A second verified slot exists at 0x0D3AA740.
    inline constexpr std::uint64_t GEngine = 0x0D2B2EC0; // STALE: build 516586 value; post-season scan found no engine-side instance at the main menu. Only used as a controller-lookup fallback; re-derive in a match with --find-anchors.
    inline constexpr std::uint64_t ActorRootComponent = 0x01C0; // SDK 516586: AActor.RootComponent (CppSDK\SDK\Engine_classes.hpp:496)
    inline constexpr std::uint64_t SceneRelativeLocation = 0x168;
    inline constexpr std::uint64_t ComponentOwner = 0x00C8; // live-verified 2026-12-06 via --find-component-owner: UActorComponent owner, the root component's pointer back to its pawn in 2467/2467 components (86 pawns); root+0x20 (outer) also matched. Same 4 KB page as the root transform (root+0x210) in 87%.
    inline constexpr std::uint64_t MoverMesh = 0x03A0; // SDK 516586: ABHMoverPawn.CharacterMeshComponent (CppSDK\SDK\BHMover_classes.hpp:392)
    inline constexpr std::uint64_t VitalityComponent = 0x0748; // SDK 516586: AWDMoverCharacter.VitalityComponent (CppSDK\SDK\WDGame_classes.hpp:13986)
    inline constexpr std::uint64_t PawnVitalityState = 0x080C; // live-verified 2026-11-15 via reflection + downed watch: FWDCharacterVitalityState on the pawn (was 0x804 pre-season)
    inline constexpr std::uint64_t BleedoutState = 0x829; // live 2026-11-15: pawn vitality enum byte (0 alive / 2 at down); was 0x820, which read a float byte (always 0x3F) post-season
    inline constexpr std::uint64_t PawnHealthCurrent = 0x81C; // live-verified 2026-11-15: inline health float on the pawn (360 full, 308 after damage)
    inline constexpr std::uint64_t PawnHealthMax = 0x830; // live-verified 2026-11-16: inline max health float (360.0); sits at +0x830, NOT +0x838 (hexdump miscount 11-15 read the 32-byte line 8 bytes late)
    inline constexpr std::uint64_t PlayerStateFactionComponent = 0x0240; // live-verified 2026-11-13 via --find-teams (post-season update; was 0x05A0 on build 516586, SDK: AWDPlayerStateSession.FactionComponent)
    inline constexpr std::uint64_t PlayerStateFactionComponentAlt = 0x05F0; // reflected WDPlayerStateSession::FactionComponent; live-verified 2026-11-19 to point at the SAME component the 0x240 chain reaches via +0x80 (one hop shorter)
    inline constexpr std::uint64_t PlayerStateSquad = 0x05F8; // live-verified 2026-11-15 in-match: per-player UWDSquadComponent instance (was 0x05A8 pre-season)
    inline constexpr bool SquadOffsetsVerified = true; // squad Guids matched across the 4-man squad, member array count == squad size
    inline constexpr std::uint64_t FactionData = 0; // post-season: the faction object at FactionComponentFaction holds the tag directly (no AWDFaction -> UWDFactionData hop; was 0x02D0 on build 516586)
    inline constexpr std::uint64_t SquadId = 0x0140; // live-verified 2026-11-15: 16-byte squad Guid on UWDSquadComponent (duplicated at +0x168); members array (count == squad size) at +0x1A0
    inline constexpr std::uint64_t SquadMembers = 0x01A0; // live 2026-11-15: TArray on UWDSquadComponent, count == squad size; entry type provisional (assumed PlayerState pointers — verify via the overlay 'squad N' log metric)
    inline constexpr std::uint64_t VitalityStateBleedoutByte = 0x001D; // live 2026-11-15: pawn+0x80C+0x1D flipped 0->2 at down, back at revive; enum mapping unconfirmed, gated by BleedoutByteVerified
    inline constexpr bool BleedoutByteVerified = false; // enum semantics of the new byte unknown (2 at down); tag path (PlayerStateLifeTag) is the primary discriminator
    inline constexpr std::uint64_t PawnLifeTag = 0x80C; // DISPROVEN 2026-11-20 (--probe-life: always 0 across 12,437 alive/critical/dead samples; it is the FWDCharacterVitalityState start). No longer read by the Reader; kept only for --dump-offsets reflection and --probe-life.
    inline constexpr std::uint64_t FactionComponentFaction = 0x0080; // live-verified 2026-11-13 via --find-teams: faction component -> faction object (was 0x0128 CachedFaction on build 516586)
    inline constexpr std::uint64_t FactionComponentTag = 0x0110; // fallback only; SDK 516586: UWDFactionComponent.FactionTag
    inline constexpr std::uint64_t FactionComponentTagAlt = 0x0100; // fallback only; SDK 516586: UWDFactionComponent.DefaultFactionTag
    inline constexpr std::uint64_t FactionTag = 0x0110; // live-verified 2026-11-13 via --find-teams: u32 faction tag id ON the faction object (one FName id per team; equality only, no name pool needed). Was 0x0030 on UWDFactionData build 516586.
    inline constexpr std::uint64_t GenericTeamId = 0x0108; // STALE: build 516586 value; post-season team byte not found (faction tag id replaces it). Guarded by GenericTeamIdVerified.
    inline constexpr bool GenericTeamIdVerified = false;
    inline constexpr std::uint64_t CameraManager = 0x0370; // SDK 516586: APlayerController.PlayerCameraManager (CppSDK\SDK\Engine_classes.hpp:28037)
    inline constexpr std::uint64_t CurrentCameraCache = 0x1560; // SDK 516586: APlayerCameraManager.CameraCachePrivate (CppSDK\SDK\Engine_classes.hpp:38475)
    inline constexpr std::uint64_t GameInstance = 0x0228; // SDK 516586: UWorld.OwningGameInstance (CppSDK\SDK\Engine_classes.hpp:12753)
    inline constexpr std::uint64_t GameInstanceAlt = 0x12C8;
    inline constexpr std::uint64_t WorldGameState = 0x01B0; // SDK 516586: UWorld.GameState (CppSDK\SDK\Engine_classes.hpp:12753)
    inline constexpr std::uint64_t WorldPersistentLevel = 0x0030; // live-verified 2026-11-14 via --find-actors: level actor TArray validated against 11/11 roster pawns
    inline constexpr std::uint64_t LevelActors = 0x00A0; // live-verified 2026-11-14 via --find-actors (2299 actors in-match)
    // Grenade/mortar indicator (capture 2026-12-10, firing range, after that
    // day's update; research/2026-12-10-projectile-capture.md). Throwables and
    // mortar shells are new actors per throw/shot, identified by type name.
    // Position: the root component's world transform (attached C4 keeps a fixed
    // relative location; the world transform follows what it is stuck to).
    inline constexpr std::uint64_t ProjectileWorldTransform = 0x0210; // live-verified 2026-12-10 via --watch-projectiles --classes --track: root+0x210 Transform equals the flight path of frag, C4 and BP_120x800mm_C; only valid candidate of 0x1D0/0x1E0/0x210
    inline constexpr double ShellGravity = 980.;  // cm/s^2; live-fitted 2026-12-10 over three BP_120x800mm_C flights (90-599 m)
    inline constexpr double ShellDrag = 4e-5;     // 1/cm, quadratic drag a=-k|v|v; live-fitted 2026-12-10 (landing replay error <=7 m at 10 s out)
    inline constexpr std::uint64_t SceneAttachParent = 0x00F0; // live 2026-12-11 (firing range, --dump-vehicles): a player root component's attach parent; the vehicle's root (its mesh) while seated in 5/5 wheeled vehicles, driver and passenger, null on foot
    inline constexpr std::uint64_t PawnHandsOnControls = 0x0420; // uint32, live 2026-12-12 (firing range, local player only, seat probes): 0 driving (quad, Humvee) and on a gun, 1 as a passenger (front, back) and on foot; provisional until a match shows it for other players
    inline constexpr std::uint64_t ActorOwner = 0x0160; // live 2026-12-10 (firing range, track dumps): null on a mine's placement preview (4/4), the placing player's object on every placed AT mine and claymore (8/8); repeated at +0x1A8
    inline constexpr std::uint64_t MinePreviewMarker = 0x0348; // live 2026-12-10 (firing range, track dumps): u32 1 then u32 4 (+0x34C) on a mine's placement preview (4/4), 0 and 0 on every placed AT mine and claymore (8/8)
    inline constexpr double PlayerFeetDrop = 60.; // cm from the local read position down to the ground; live 2026-12-10 (grenades at rest 57-63 cm below)
    inline constexpr std::uint64_t GameStatePlayerArray = 0x02D0; // SDK 516586: AGameStateBase.PlayerArray (CppSDK\SDK\Engine_classes.hpp:33337)
    inline constexpr std::uint64_t UObjectClass = 0x10;
    inline constexpr std::uint64_t PawnPlayerState = 0x02D8; // SDK 516586: APawn.PlayerState (CppSDK\SDK\Engine_classes.hpp:27833)
    inline constexpr std::uint64_t ControllerPawn = 0x02F8; // SDK 516586: AController.Pawn (CppSDK\SDK\Engine_classes.hpp:14042)
    inline constexpr std::uint64_t PlayerStatePawn = 0x0330; // SDK 516586: APlayerState.PawnPrivate (CppSDK\SDK\Engine_classes.hpp:38648)
    inline constexpr std::uint64_t ControllerPawnCurrent = 0x0360; // SDK 516586: APlayerController.AcknowledgedPawn (CppSDK\SDK\Engine_classes.hpp:28037)
    inline constexpr std::uint64_t ControllerPawnAlt = 0x0308; // SDK 516586: AController.Character (CppSDK\SDK\Engine_classes.hpp:14042)
    inline constexpr std::uint64_t ControllerPlayerState = 0x02C0; // SDK 516586: AController.PlayerState (CppSDK\SDK\Engine_classes.hpp:14042)
    inline constexpr std::uint64_t LocalPlayers = 0x0038; // SDK 516586: UGameInstance.LocalPlayers (CppSDK\SDK\Engine_classes.hpp:33075)
    inline constexpr std::uint64_t LocalPlayerController = 0x0030; // SDK 516586: UPlayer.PlayerController (CppSDK\SDK\Engine_classes.hpp:2237)
    inline constexpr std::uint64_t SkinnedAssetFallback = 0x05A8; // tried when SkinnedAsset reads null (vehicle survey 2026-12-11)
    inline constexpr std::uint64_t VehicleHullMesh = 0x0760; // live 2026-12-11 (firing range, --dump-vehicles): WDWheeledVehiclePawn and B_TNK_01_C skeletal mesh, which is also the actor's root
    inline constexpr std::uint64_t VehicleGunMesh = 0x0370;  // live 2026-12-11: WDVehicleWeapon skeletal mesh (tank turrets, mounted guns); 0.8-4 m from the gun's root
    // Vehicle team (live 2026-12-12, --dump-vehicles team search): a hull holds its
    // own WDFactionComponent, at a field that differs per class (WDRotaryVehicle
    // +0xBD8, WDWheeledVehiclePawn +0xC28, B_TNK_01_C +0xC38), so the overlay finds it per type by class name
    // (core/Vehicles.h); the tag id sits at component+FactionTag like the player's.
    inline constexpr std::uint64_t VehicleScanBytes = 0x2000;
    inline constexpr std::uint64_t SkinnedAsset = 0x05B0; // SDK 516586: USkinnedMeshComponent.SkinnedAsset (CppSDK\SDK\Engine_classes.hpp:2722)

    // Visibility check: a mesh whose LastRenderTime tracks world time is on
    // someone's screen. Offsets discovered via --watch-visible (ticks while
    // visible, freezes while occluded); both must be live-verified before the
    // render path tints by visibility.
    inline constexpr bool MeshLastRenderVerified = false;
    inline constexpr std::uint64_t MeshLastRenderTime = 0; // UPrimitiveComponent render-time float on the mesh we already read (Player.mesh); TBD via --watch-visible
    inline constexpr std::uint64_t WorldTimeSeconds = 0; // UWorld.TimeSeconds or GameState equivalent; TBD (candidate value at a VISIBLE mark = world time at that moment)
    // Game world clock (double, seconds, rises 1.0/s; --find-clock 2026-11-20).
    // Read with every motion capture and live camera read so positions and
    // camera frames are timed by the game frame that produced them.
    inline constexpr std::uint64_t WorldClock = 0x180;
    inline constexpr std::uint64_t RawRefBoneInfo = 0x2E0;
    // Double-buffered component-space bone transforms: two TArray<FTransform>
    // at mesh+0x620 (buffer 0) and mesh+0x630 (buffer 1), and the index of the
    // one the game currently reads (CurrentReadComponentTransforms; its
    // editable twin sits at +0x684 holding the other value). Live 2026-12-09
    // (--find-pose-index, 48k samples): the index flips nearly every game
    // frame; reading a fixed buffer flickered on 5% of downed reads (up to
    // 175 cm), the buffer this index names on none, alive or downed.
    inline constexpr std::uint64_t ComponentTransformsBuffer0 = 0x620;
    inline constexpr std::uint64_t ComponentTransformsBuffer1 = 0x630;
    inline constexpr std::uint64_t CurrentReadComponentTransforms = 0x688;
    inline constexpr std::uint64_t NamePoolBlocks = 0x20; // SDK 516586: Basic.hpp / GObjects-Dump.txt, build 516586
}
