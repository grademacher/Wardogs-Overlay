#pragma once
#include <cstdint>
// Wardogs build 516586. Native pose layouts remain runtime-validated.
namespace Wardogs::Offsets {
    inline constexpr std::uint64_t PlayerInventory=0x758;
    inline constexpr std::uint64_t InventoryHeldItem=0x8E0;
    inline constexpr std::uint64_t HeldItemId=0x328; // ABHItem.ItemId, SDK 516586

    // Replicated FString on AWDPlayerState, alongside OnRep_PublicName.
    inline constexpr std::uint64_t PlayerPublicName = 0x0430;
    inline constexpr std::uint64_t PlayerName = 0x0350; // SDK 516586: APlayerState.PlayerNamePrivate (FString)
    inline constexpr std::uint64_t PlayerStateLifeTag = 0x674; // AWDPlayerStateSession.VitalityStateTag
    inline constexpr bool CurrentHealthVerified = true; // live-verified 2026-11-13 via --watch-health: 0->100 at spawn, 100->0 exactly when the bleedout byte flipped to downed
    inline constexpr std::uint64_t VitalityCurrent = 0x0174; // live-verified 2026-11-13 via --watch-health (UWDVitalityComponent current health)
    inline constexpr std::uint64_t VitalityMax = 0x0130; // live-verified 2026-11-13: stable 100.0 while current moved; +0x12C is an identical-looking alternate if max ever misbehaves (SDK's 0x0134 now holds 10.0, not max health)
    inline constexpr std::uint64_t GNames = 0x0D121E40; // live-verified 2026-11-15 via --find-anchors lazy-init pair scan (UE 5.4.4+ inlines the pool reference; the legacy 48 8D 15 pattern no longer exists in this binary). 116/256 sampled names resolve. Was 0x0D3376A0 (decoy table, never a real pool).
    inline constexpr std::uint64_t GWorld = 0x0D380E08; // live-verified 2026-11-13 via --find-anchors structural scan (post-season update; was 0x0D2AFC08 on build 516586)
    inline constexpr std::uint64_t GEngine = 0x0D2B2EC0; // STALE: build 516586 value; post-season scan found no engine-side instance at the main menu. Only used as a controller-lookup fallback; re-derive in a match with --find-anchors.
    inline constexpr std::uint64_t ActorRootComponent = 0x01C0; // SDK 516586: AActor.RootComponent (CppSDK\SDK\Engine_classes.hpp:496)
    inline constexpr std::uint64_t SceneRelativeLocation = 0x168;
    inline constexpr std::uint64_t MoverMesh = 0x03A0; // SDK 516586: ABHMoverPawn.CharacterMeshComponent (CppSDK\SDK\BHMover_classes.hpp:392)
    inline constexpr std::uint64_t VitalityComponent = 0x0748; // SDK 516586: AWDMoverCharacter.VitalityComponent (CppSDK\SDK\WDGame_classes.hpp:13986)
    inline constexpr std::uint64_t PawnVitalityState = 0x0804; // SDK 516586: AWDMoverCharacter.CurrentDeathState (CppSDK\SDK\WDGame_classes.hpp:13986)
    inline constexpr std::uint64_t BleedoutState = 0x820;              // Updated from 0x810
    inline constexpr std::uint64_t PlayerStateFactionComponent = 0x0240; // live-verified 2026-11-13 via --find-teams (post-season update; was 0x05A0 on build 516586, SDK: AWDPlayerStateSession.FactionComponent)
    inline constexpr std::uint64_t PlayerStateSquad = 0x05A8; // STALE: build 516586 value; post-season reads produce garbage squad ids (would falsely mark enemies friendly). Guarded by SquadOffsetsVerified.
    inline constexpr bool SquadOffsetsVerified = false;
    inline constexpr std::uint64_t FactionData = 0; // post-season: the faction object at FactionComponentFaction holds the tag directly (no AWDFaction -> UWDFactionData hop; was 0x02D0 on build 516586)
    inline constexpr std::uint64_t SquadId = 0x0140; // STALE: build 516586 value; re-derive with --find-teams
    inline constexpr std::uint64_t VitalityStateBleedoutByte = 0x001C; // live-confirmed 2026-11-13 (flipped 0->1 HoldingOn at down); SDK 516586: FWDCharacterVitalityState.CurrentBleedoutState
    inline constexpr std::uint64_t PawnLifeTag = 0x80C;                // Updated from 0x7FC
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
    // Grenade projectiles (pooled actors in the level list; class pointer is
    // NOT stable across matches — detect behaviorally via the countdown).
    inline constexpr std::uint64_t ProjectileFuseTime = 0x00FC; // live-verified 2026-11-14 via --watch-projectiles: float seconds-to-detonation, counts through 0 at the blast (twin timer at +0x104)
    inline constexpr std::uint64_t ProjectileFuseTimeAlt = 0x0104; // live-verified 2026-11-14: second countdown float, same behavior
    inline constexpr std::uint64_t ProjectilePositionA = 0x0108; // live-verified 2026-11-14: replicated position copy on the actor struct (flight tracked 46-60 m at 10 Hz)
    inline constexpr std::uint64_t ProjectilePositionB = 0x0320; // live-verified 2026-11-14: second position copy
    inline constexpr std::uint64_t ProjectilePositionC = 0x0500; // live-verified 2026-11-14 (first match's grenade type): position offset varies by grenade class — try all three
    inline constexpr bool ProjectileOffsetsVerified = true;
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
    inline constexpr std::uint64_t SkinnedAsset = 0x05B0; // SDK 516586: USkinnedMeshComponent.SkinnedAsset (CppSDK\SDK\Engine_classes.hpp:2722)

    // Visibility check: a mesh whose LastRenderTime tracks world time is on
    // someone's screen. Offsets discovered via --watch-visible (ticks while
    // visible, freezes while occluded); both must be live-verified before the
    // render path tints by visibility.
    inline constexpr bool MeshLastRenderVerified = false;
    inline constexpr std::uint64_t MeshLastRenderTime = 0; // UPrimitiveComponent render-time float on the mesh we already read (Player.mesh); TBD via --watch-visible
    inline constexpr std::uint64_t WorldTimeSeconds = 0; // UWorld.TimeSeconds or GameState equivalent; TBD (candidate value at a VISIBLE mark = world time at that moment)
    inline constexpr std::uint64_t RawRefBoneInfo = 0x2E0;
    inline constexpr std::uint64_t NamePoolBlocks = 0x20; // SDK 516586: Basic.hpp / GObjects-Dump.txt, build 516586
}
