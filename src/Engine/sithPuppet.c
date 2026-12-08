#include "sithPuppet.h"

#include "General/stdMath.h"
#include "General/stdHashTable.h"
#include "Engine/sithAnimClass.h"
#include "Gameplay/sithTime.h"
#include "World/sithSector.h"
#include "World/jkPlayer.h"
#include "Engine/sithCollision.h"
#include "Engine/sithIntersect.h"
#include "Gameplay/sithPlayerActions.h"
#include "Main/jkGame.h"
#include "Engine/rdPuppet.h"
#include "World/sithSoundClass.h"
#include "World/sithSurface.h"
#include "stdPlatform.h"
#include "AI/sithAI.h"
#include "jk.h"

#include "sithPhysics.h"
#include "General/stdMath.h"

#include "General/stdFont.h"
#include "General/stdString.h"

#include "Primitives/rdQuat.h"
#include "Engine/sithCamera.h"
#include "World/sithWorld.h"
#include <math.h>

#ifdef PUPPET_PHYSICS
#include "Modules/sith/Engine/sithRagdoll.h"
#endif

static const char* sithPuppet_animNames[43 + 2] = {
	"--RESERVED--",
	"stand",
	"walk",
	"run",
	"walkback",
	"strafeleft",
	"straferight",
	"death",
	"fire",
	"fire3",
	"fire4",
	"death2",
	"hit",
	"hit2",
	"rising",
	"toss",
	"place",
	"drop",
	"fire2",
	"fall",
	"land",
	"crouchforward",
	"crouchback",
	"activate",
	"magic",
	"choke",
	"leap",
	"jump",
	"reserved",
	"block",
	"block2",
	"turnleft",
	"turnright",
	"fidget",
	"fidget2",
	"magic2",
	"magic3",
	"victory",
	"windup",
	"holster",
	"drawfists",
	"drawgun",
	"drawsaber",

	// MOTS
	"charge",
	"buttpunch"
};

#ifdef ANIMCLASS_NAMES
stdHashTable* sithPuppet_jointNamesToIdxHashtable = NULL;

static const char* sithPuppet_jointNames[] =
{
	"head",
	"neck",
	"torso",
	"weapon",
	"weapon2",
	"aim",
	"aim2",
	"turretpitch",
	"turretyaw",
	"free",
};
#endif

enum MARKERS
{
	MARKER_STOP = 0,
	MARKER_WALK_LEFT = 1,
	MARKER_WALK_RIGHT = 2,
	MARKER_AI_FIRE = 3,
	MARKER_ENABLE_SABER_DAMAGE = 4,
	MARKER_DISABLE_SABER_DAMAGE = 5,
	MARKER_SWIM_LEFT = 6,
	MARKER_TREAD_WATER = 7,
	MARKER_RUN_LEFT = 8,
	MARKER_RUN_RIGHT = 9,
	MARKER_CORPSE_HIT = 10,
	MARKER_JUMP_LOW = 11,
	MARKER_JUMP_HIGH = 12,
	MARKER_SWIM_RIGHT = 13,
	MARKER_RESET_SABER_DAMAGE = 14,
	MARKER_AI_LEAP = 15,
	MARKER_AI_CHARGE = 16
};

#ifdef ANIM_BLEND_V2

#define SITHLOCO_TRACK(i) (RDPUPPET_NUM_TRACKS + (i))

static const int sithPuppet_locomotionAnims[SITHLOCO_NUM_ENTRIES] =
{
	SITH_ANIM_STAND,
	SITH_ANIM_WALK,
	SITH_ANIM_RUN,
	SITH_ANIM_WALKBACK,
	SITH_ANIM_STRAFELEFT,
	SITH_ANIM_STRAFERIGHT,
	SITH_ANIM_TURNLEFT,
	SITH_ANIM_TURNRIGHT
};

static int sithPuppet_IsLeftFootStep(int marker)
{
	return marker == MARKER_WALK_LEFT || marker == MARKER_RUN_LEFT || marker == MARKER_SWIM_LEFT;
}

static int sithPuppet_IsRightFootStep(int marker)
{
	return marker == MARKER_WALK_RIGHT || marker == MARKER_RUN_RIGHT || marker == MARKER_SWIM_RIGHT;
}

// note: the markers are slightly behind the actual foot down in Kyle's animations but it works out mostly fine
void sithPuppet_CacheFootStepMarkers(rdKeyframe* keyframe)
{
	keyframe->bHasFootSteps = 0;
	keyframe->footStepLeft = 0.0f;
	keyframe->footStepRight = 0.5f;

	if (!keyframe->numFrames)
		return;

	int bFoundLeft = 0;
	int bFoundRight = 0;
	flex_t numFrames = (flex_t)keyframe->numFrames;

	for (uint32_t i = 0; i < keyframe->numMarkers && i < 8; i++)
	{
		int marker = keyframe->markers.marker_int[i];
		flex_t phase = stdMath_Wrap01(keyframe->markers.marker_float[i] / numFrames);

		if (!bFoundLeft && sithPuppet_IsLeftFootStep(marker))
		{
			keyframe->footStepLeft = phase;
			bFoundLeft = 1;
		}
		else if (!bFoundRight && sithPuppet_IsRightFootStep(marker))
		{
			keyframe->footStepRight = phase;
			bFoundRight = 1;
		}
	}

	if (bFoundLeft && bFoundRight && keyframe->footStepLeft != keyframe->footStepRight)
		keyframe->bHasFootSteps = 1;
}

static int sithPuppet_IsLocomotionAnim(int anim)
{
	for (int i = 0; i < SITHLOCO_NUM_ENTRIES; i++)
	{
		if (sithPuppet_locomotionAnims[i] == anim)
			return 1;
	}
	return 0;
}

// matches the trn speed of the original
static flex_t sithPuppet_GetTurnAmount(sithThing* thing)
{
	// full turn for AI
	if (thing->controlType == SITH_CT_AI && thing->actor)
		return (thing->actor->flags & SITHAI_MODE_TURNING) ? -0.02f : 0.0f;

	return thing->physicsParams.angVel.y * 0.0002f;
}

static void sithPuppet_GetLocomotionWeights(sithThing* thing, sithAnimclassMode* pMode, int anim, const rdVector3* pLocalVel, flex_t* pOutWeights)
{
	_memset(pOutWeights, 0, sizeof(flex_t) * SITHLOCO_NUM_ENTRIES);

	// todo: should these be in engine_config.h? they're tweaked to match the original...
	const flex_t moveFull = 0.3f;  // speed where moving fully replaces idle
	const flex_t walkSpeed = 0.5f; // walk to run crossover
	const flex_t runSpeed = 1.5f; // speed where running fully replaces walking
	const flex_t turnStart = 0.01f; // speed where turning starts to blend in
	const flex_t turnFull = 0.02f; // speed where turning fully replaces idle

	flex_t speed = rdVector_Len2(pLocalVel); // truncated to XY
	flex_t moveWeight = stdMath_Saturate(speed / moveFull);
	flex_t runWeight = stdMath_Saturate((speed - walkSpeed) / (runSpeed - walkSpeed));
	flex_t restWeight = 1.0f - moveWeight;

	// at rest the animation is split between idle and turning in place
	flex_t turn = sithPuppet_GetTurnAmount(thing);
	flex_t turnWeight = stdMath_SmoothStep(turnStart, turnFull, stdMath_Fabs(turn));
	int turnEntry = (turn > 0.0f) ? SITHLOCO_TURNRIGHT : SITHLOCO_TURNLEFT;
	if (!pMode->keyframe[sithPuppet_locomotionAnims[turnEntry]].keyframe)
		turnWeight = 0.0f;

	pOutWeights[turnEntry] = restWeight * turnWeight;
	pOutWeights[SITHLOCO_IDLE] = restWeight * (1.0f - turnWeight);

	if (speed <= 1e-3f)
		return;

	// Kyle's strafe keyframes always have the left foot forward so they can't be mixed with run/walk :(
	// instead branch on the animation and set the weights by hand instead of weighing them by velocity/motion
	if (anim == SITH_ANIM_STRAFELEFT)
	{
		pOutWeights[SITHLOCO_LEFT] = moveWeight;
	}
	else if (anim == SITH_ANIM_STRAFERIGHT)
	{
		pOutWeights[SITHLOCO_RIGHT] = moveWeight;
	}
	else if (pLocalVel->y >= 0.0f)
	{
		pOutWeights[SITHLOCO_WALK] = moveWeight * (1.0f - runWeight);
		pOutWeights[SITHLOCO_RUN] = moveWeight * runWeight;
	}
	else
	{
		pOutWeights[SITHLOCO_BACK] = moveWeight;
	}
}

// this is a really gross brute force search function to find the gait whos leg pose is closest to the idle pose
// it's needed to match the feet as we move forward, preventing the feet from swinging outward in just a few frames
static flex_t sithPuppet_FindIdleMatchGait(sithThing* pThing, rdKeyframe* pIdle, rdKeyframe* pMove, flex_t idleFrame)
{
	if (!pIdle || !pMove || !pMove->numFrames)
		return 0.0f;

#ifdef PUPPET_PHYSICS
	// leg joints come from the ragdoll definition, same as the foot IK
	if (!pThing->animclass || !pThing->animclass->ragdoll)
		return 0.0f;

	// todo: cache these...
	static const char* legNames[] = {
		"lthigh",
		"rthigh",
		"lcalf",
		"rcalf"
	};

	int legJoints[ARRAY_SIZE(legNames)];
	int hasLegs = 0;
	for (int i = 0; i < (int)ARRAY_SIZE(legNames); i++)
	{
		legJoints[i] = sithPuppet_ResolveJoint(pThing, -1, legNames[i]);
		if (legJoints[i] >= 0)
			hasLegs = 1;
	}

	if (!hasLegs)
		return 0.0f;

	// sample across the key (ew)
	const int numSteps = 32;

	flex_t bestGait = 0.0f;
	flex_t bestScore = -1.0f;
	for (int i = 0; i < numSteps; i++)
	{
		flex_t gait = (flex_t)i / (flex_t)numSteps;
		flex_t moveFrame = rdKeyframe_GaitToPhase(pMove, gait) * (flex_t)pMove->numFrames;
		flex_t score = 0.0f;

		for (int j = 0; j < (int)ARRAY_SIZE(legJoints); j++)
		{
			int nodeIdx = legJoints[j];
			if (nodeIdx < 0)
				continue;

			rdHierarchyNode node = {0};
			node.idx = nodeIdx;

			rdVector3 idlePos;
			rdQuat idleRot;
			if (!rdPuppet_SampleKeyframeNode(pIdle, &node, idleFrame, &idlePos, &idleRot))
				continue;

			rdVector3 movePos;
			rdQuat moveRot;
			if (!rdPuppet_SampleKeyframeNode(pMove, &node, moveFrame, &movePos, &moveRot))
				continue;

			score += stdMath_Fabs(rdQuat_Dot(&idleRot, &moveRot));
		}

		if (score > bestScore)
		{
			bestScore = score;
			bestGait = gait;
		}
	}
	return bestGait;
#else
	return 0.0f;
#endif
}

// each locomotion keyframe plays in its own track, weighted by playSpeed
static void sithPuppet_UpdateLocomotionWeights(sithThing* pThing, const flex_t* pWeights, flex_t deltaSeconds)
{
	sithPuppet* pPuppet = pThing->puppet;
	rdPuppet* pRdThing = pThing->rdthing.puppet;
	sithAnimclassMode* pMode = &pThing->animclass->modes[pPuppet->majorMode];

	const flex_t blendWeight = 1.0f - expf(-deltaSeconds / 0.1f);

	int dominant = -1;
	flex_t dominantWeight = 0.0f;
	flex_t restWeight = 0.0f;
	for (int i = 0; i < SITHLOCO_NUM_ENTRIES; i++)
	{
		int track = SITHLOCO_TRACK(i);

		sithAnimclassEntry* pEntry = &pMode->keyframe[sithPuppet_locomotionAnims[i]];
		
		// set the track keyframe if it changed, or clear it if the weight is 0
		rdKeyframe* pKeyframe = (pWeights[i] > 0.0f || pRdThing->tracks[track].keyframe) ? pEntry->keyframe : NULL;

		// a mode change (switching weapons) swaps the keyframe of a playing slot and causes the gait to reset so we need to transfer that to avoid restarting at frame 0/weight 0
		rdKeyframe* pOldKeyframe = pRdThing->tracks[track].keyframe;
		int bSwapping = pOldKeyframe && pKeyframe && pOldKeyframe != pKeyframe && pOldKeyframe->numFrames && pKeyframe->numFrames;
		flex_t oldWeight = pRdThing->tracks[track].playSpeed;
		flex_t oldGait = bSwapping ? rdKeyframe_PhaseToGait(pOldKeyframe, pRdThing->tracks[track].curFrame / (flex_t)pOldKeyframe->numFrames) : 0.0f;

		rdPuppet_SetTrackKeyframe(pRdThing, track, pKeyframe, pEntry->lowPri, pEntry->highPri);

		if (bSwapping)
		{
			rdPuppetTrack* pSwapped = &pRdThing->tracks[track];
			flex_t frame = rdKeyframe_GaitToPhase(pKeyframe, oldGait) * (flex_t)pKeyframe->numFrames;
			pSwapped->curFrame = frame;
			pSwapped->prevFrame = frame; // don't fire the markers we skipped over
			pSwapped->playSpeed = oldWeight;
		}

		// if the track ended up empty, skip it
		rdPuppetTrack* pTrack = &pRdThing->tracks[track];
		if (!pTrack->keyframe)
			continue;

		// entry flags, same meaning as in sithPuppet_StartKey
		int isVelocity = (pEntry->flags & SITHANIMCLASS_ENTRY_VELOCITY) != 0;
		if (isVelocity)
			pTrack->status |= RDPUPPET_TRACK_PAUSED; // advanced by distance in sithPuppet_Tick
		else
			pTrack->status &= ~RDPUPPET_TRACK_PAUSED; // advanced by fps

		flex_t w = (pEntry->flags & SITHANIMCLASS_ENTRY_NO_FADE) ? pWeights[i] : stdMath_Lerp(pTrack->playSpeed, pWeights[i], blendWeight);
		if (w < 0.001f && pWeights[i] <= 0.0f)
		{
			rdPuppet_SetTrackKeyframe(pRdThing, track, NULL, 0, 0);
			continue;
		}

		rdPuppet_SetTrackWeight(pRdThing, track, w);

		if (!isVelocity)
		{
			restWeight += w;
		}
		else if (w > dominantWeight)
		{
			dominantWeight = w;
			dominant = i;
		}
	}

	// starting to move from rest, pick the gait closest to the idle pose so the legs don't snap
	int newDominant = (dominant >= 0) ? SITHLOCO_TRACK(dominant) : -1;
	if (newDominant >= 0 && pPuppet->locoTrack < 0 && pRdThing->tracks[newDominant].playSpeed < 0.1f && pRdThing->tracks[SITHLOCO_TRACK(SITHLOCO_IDLE)].keyframe)
	{
		rdPuppetTrack* pIdle = &pRdThing->tracks[SITHLOCO_TRACK(SITHLOCO_IDLE)];
		rdPuppetTrack* pMove = &pRdThing->tracks[newDominant];

		// todo: we need a better way to do this...
		flex_t gait = sithPuppet_FindIdleMatchGait(pThing, pIdle->keyframe, pMove->keyframe, pIdle->curFrame);
		flex_t frame = rdKeyframe_GaitToPhase(pMove->keyframe, gait) * (flex_t)pMove->keyframe->numFrames;
		pMove->curFrame = frame;
		pMove->prevFrame = frame;
	}

	// only the dominant moving track triggers footstep markers/callbacks
	for (int i = 0; i < SITHLOCO_NUM_ENTRIES; i++)
	{
		if (i == dominant)
			pRdThing->tracks[SITHLOCO_TRACK(i)].callback = sithPuppet_DefaultCallback;
		else
			pRdThing->tracks[SITHLOCO_TRACK(i)].callback = NULL;
	}

	pPuppet->locoTrack = newDominant;
}

static int sithPuppet_UpdateLocomotion(sithThing* pThing, int anim, const rdVector3* pLocalVel)
{
	if (!jkPlayer_smoothAnims)
		return 0;

	flex_t weights[SITHLOCO_NUM_ENTRIES] = {0};

	sithPuppet* pPuppet = pThing->puppet;
	if (!sithPuppet_IsLocomotionAnim(anim))
	{
		sithPuppet_UpdateLocomotionWeights(pThing, weights, sithTime_deltaSeconds);
		return 0;
	}

	sithAnimclassMode* pMode = &pThing->animclass->modes[pPuppet->majorMode];

	sithPuppet_GetLocomotionWeights(pThing, pMode, anim, pLocalVel, weights);
	sithPuppet_UpdateLocomotionWeights(pThing, weights, sithTime_deltaSeconds);

	// the original tracks fade out whatever they were playing
	rdPuppet* pRdThing = pThing->rdthing.puppet;
	if (pPuppet->otherTrack >= 0)
	{
		if (pRdThing->tracks[pPuppet->otherTrack].keyframe)
			rdPuppet_ReleaseTrack(pRdThing, pPuppet->otherTrack, 0.2f);

		pPuppet->otherTrack = -1;
	}

	// moving cancels fidgets
	int bIsResting = (anim == SITH_ANIM_STAND || anim == SITH_ANIM_TURNLEFT || anim == SITH_ANIM_TURNRIGHT);
	if (!bIsResting && pPuppet->currentTrack >= 0)
	{
		if (pRdThing->tracks[pPuppet->currentTrack].keyframe)
			rdPuppet_ReleaseTrack(pRdThing, pPuppet->currentTrack, 0.1f);

		pPuppet->currentTrack = -1;
	}

	if (pPuppet->playingAnim != &pMode->keyframe[anim])
		pPuppet->animStartedMs = sithTime_curMs;

	pPuppet->currentAnimation = anim;
	pPuppet->playingAnim = &pMode->keyframe[anim];
	return 1;
}

static int sithPuppet_IsLocomotionKeyframe(sithAnimclassMode* pMode, rdKeyframe* pKeyframe)
{
	static const int anims[] =
	{
		SITH_ANIM_WALK,
		SITH_ANIM_RUN,
		SITH_ANIM_WALKBACK,
		SITH_ANIM_STRAFELEFT,
		SITH_ANIM_STRAFERIGHT
	};	
	
	if (!pKeyframe)
		return 0;

	for (int i = 0; i < (int)(sizeof(anims) / sizeof(anims[0])); i++)
	{
		if (pMode->keyframe[anims[i]].keyframe == pKeyframe)
			return 1;
	}

	return 0;
}

static void sithPuppet_SyncLocomotion(sithThing* pThing, int activeTrack)
{
	rdPuppet* pRdThing = pThing->rdthing.puppet;
	rdKeyframe* pKeyframe = pRdThing->tracks[activeTrack].keyframe;
	sithAnimclassMode* pMode = &pThing->animclass->modes[pThing->puppet->majorMode];
	if (!pKeyframe || !pKeyframe->numFrames || !sithPuppet_IsLocomotionKeyframe(pMode, pKeyframe))
		return;

	flex_t gait = rdKeyframe_PhaseToGait(pKeyframe, pRdThing->tracks[activeTrack].curFrame / (flex_t)pKeyframe->numFrames);
	for (int i = 0; i < RDPUPPET_MAX_TRACKS; i++)
	{
		rdPuppetTrack* pTrack = &pRdThing->tracks[i];
		if (i == activeTrack)
			continue;

		// skip tracks that aren't locomotion or are timed
		if (i < RDPUPPET_NUM_TRACKS ? (!(pTrack->status & RDPUPPET_TRACK_FADEOUT) || pTrack->speed != 0.0f) : !(pTrack->status & RDPUPPET_TRACK_PAUSED))
			continue;

		if (!pTrack->keyframe || !pTrack->keyframe->numFrames || !sithPuppet_IsLocomotionKeyframe(pMode, pTrack->keyframe))
			continue;

		flex_t numFrames = (flex_t)pTrack->keyframe->numFrames;
		flex_t delta = rdKeyframe_GaitToPhase(pTrack->keyframe, gait) * numFrames - pTrack->prevFrame;
		if (delta < 0.0f)
			delta += numFrames;

		if (delta <= 0.0f)
			continue;

		// hack: temporarily unhook the callback so the markers don't fire
		rdPuppetTrackCallback_t callback = pTrack->callback;
		pTrack->callback = NULL;
		rdPuppet_AdvanceTrack(pRdThing, i, delta);
		pTrack->callback = callback;
	}
}
#endif

#ifdef PUPPET_PHYSICS
static void sithPuppet_GetJointPos(rdThing* pThing, int nodeIdx, rdVector3* pOut)
{
	rdVector3 negPivot;
	rdVector_Neg3(&negPivot, &pThing->model3->hierarchyNodes[nodeIdx].pivot);
	rdMatrix_TransformPoint34(pOut, &negPivot, &pThing->hierarchyNodeMatrices[nodeIdx]);
}

static void sithPuppet_RotateSubtree(rdThing* pThing, rdHierarchyNode* pNode, const rdVector3* pCenter, rdQuat* pRotation)
{
	rdMatrix34* pMatrix = &pThing->hierarchyNodeMatrices[pNode->idx];

	// build the quats
	rdQuat orient, rotated;
	rdQuat_BuildFrom34(&orient, pMatrix);
	rdQuat_Mul(&rotated, pRotation, &orient);
	rdQuat_NormalizeAcc(&rotated);

	// compute the new position
	rdVector3 rel, pos;
	rdVector_Sub3(&rel, &pMatrix->scale, pCenter);
	rdQuat_TransformVector(&pos, pRotation, &rel);
	rdVector_Add3Acc(&pos, pCenter);

	rdQuat_ToMatrixPos(pMatrix, &rotated, &pos);

	// recurse to children
	rdHierarchyNode* pChild = pNode->child;
	for (int i = 0; i < pNode->numChildren && pChild; i++)
	{
		sithPuppet_RotateSubtree(pThing, pChild, pCenter, pRotation);
		pChild = pChild->nextSibling;
	}
}

static flex_t sithPuppet_TraceGround(sithSector* pSector, sithThing* pThing, const rdVector3* pStart, const rdVector3* pDown, flex_t maxDist, rdVector3* pOutNormal)
{
	flex_t best = -1.0f;
	sithCollision_SearchRadiusForThings(pSector, pThing, pStart, pDown, maxDist, 0.0f, SITH_RAYCAST_IGNORE_THINGS);
	for (sithCollisionSearchEntry* pEntry = sithCollision_NextSearchResult(); pEntry; pEntry = sithCollision_NextSearchResult())
	{
		if (!(pEntry->hitType & SITHCOLLISION_WORLD))
			continue;

		if (best < 0.0f || pEntry->distance < best)
		{
			best = pEntry->distance;
			if (pOutNormal)
				rdVector_Copy3(pOutNormal, &pEntry->hitNorm);
		}
	}
	sithCollision_SearchClose();
	return best;
}

static flex_t sithPuppet_FootGroundOffset(sithThing* pThing, const rdVector3* pFootPos, rdVector3* pOutNormal)
{
	const rdVector3* pUp = &pThing->lookOrientation.uvec;
	rdVector_Copy3(pOutNormal, pUp);

	// start at the foot position and move up to the thing center, then cast down to find the ground under the foot
	rdVector3 start, toCenter;
	rdVector_Sub3(&toCenter, &pThing->position, pFootPos);
	rdVector_Copy3(&start, pFootPos);
	rdVector_MultAcc3(&start, pUp, rdVector_Dot3(&toCenter, pUp));

	// the start point could cross an adjoin from the things sector (straddling a ledge) so we want to cast from the sector under the foot if possible
	sithSector* pFootSector = sithCollision_GetSectorLookAt(pThing->sector, &pThing->position, &start, 0.0f);
	if (!pFootSector)
		pFootSector = pThing->sector;

	rdVector3 down;
	rdVector_Neg3(&down, pUp);

	flex_t footIKOffset = (pThing->physicsParams.physflags & SITH_PF_CROUCHING) ? FOOTIK_MAX_OFFSET_CROUCHED : FOOTIK_MAX_OFFSET;
	flex_t standHeight;
	if (pThing->physicsParams.physflags & SITH_PF_CROUCHING)
	{
		standHeight = -(pThing->moveSize - -0.01);
	} 
	else
	{
		standHeight = sithPhysics_ThingGetInsertOffsetZ(pThing);
	}

	rdVector3 footNormal;
	flex_t maxDist = standHeight + footIKOffset + 0.05f;
	flex_t hitDist = sithPuppet_TraceGround(pFootSector, pThing, &start, &down, maxDist, &footNormal);
	if (hitDist < 0.0f)
		return 0.0f;

	flex_t offset = standHeight - hitDist;

	// fail if we're on a steep ledge or cliff that's too high
	if (stdMath_Fabs(offset) > footIKOffset)
		return 0.0f;

	rdVector_Copy3(pOutNormal, &footNormal);
	return offset;
}

static void sithPuppet_SolveLeg(rdThing* pRdThing, int thighIdx, int calfIdx, int footIdx, flex_t offset)
{
	// fetch the joint positions
	rdVector3 hip, knee, foot;
	sithPuppet_GetJointPos(pRdThing, thighIdx, &hip);
	sithPuppet_GetJointPos(pRdThing, calfIdx, &knee);
	sithPuppet_GetJointPos(pRdThing, footIdx, &foot);

	rdVector3 target = foot;
	rdVector_MultAcc3(&target, &pRdThing->parentSithThing->lookOrientation.uvec, offset);

	// compute the leg vectors
	rdVector3 hipToKnee, kneeToFoot, kneeToHip, hipToTarget;
	rdVector_Sub3(&hipToKnee, &knee, &hip);
	rdVector_Sub3(&kneeToFoot, &foot, &knee);
	rdVector_Neg3(&kneeToHip, &hipToKnee);
	rdVector_Sub3(&hipToTarget, &target, &hip);

	flex_t a = rdVector_Len3(&hipToKnee);
	flex_t b = rdVector_Len3(&kneeToFoot);
	if (a < 0.001f || b < 0.001f)
		return;

	flex_t d = stdMath_Clamp(rdVector_Len3(&hipToTarget), stdMath_Fabs(a - b) + 0.001f, a + b - 0.001f);

	// knee hinge axis comes from the leg plane
	// straight legs hinge around the side axis
	rdVector3 hingeAxis;
	rdVector_Cross3(&hingeAxis, &kneeToHip, &kneeToFoot);
	if (rdVector_Len3(&hingeAxis) < 0.0001f)
		rdVector_Copy3(&hingeAxis, &pRdThing->parentSithThing->lookOrientation.rvec);

	rdVector_Normalize3Acc(&hingeAxis);

	// bend the knee so the hip to foot distance matches hip to target
	rdHierarchyNode* pNodes = pRdThing->model3->hierarchyNodes;

	flex_t currentKnee = rdVector_AngleBetween(&kneeToHip, &kneeToFoot);
	flex_t targetKnee = acosf(stdMath_Clamp((a * a + b * b - d * d) / (2.0f * a * b), -1.0f, 1.0f));
	flex_t kneeDelta = (targetKnee - currentKnee) * (180.0f / 3.14159265f); // gotta be in degrees for rdQuat
	if (stdMath_Fabs(kneeDelta) > 0.01f)
	{
		rdQuat kneeQuat;
		rdQuat_BuildFromAxisAngle(&kneeQuat, &hingeAxis, kneeDelta);
		sithPuppet_RotateSubtree(pRdThing, &pNodes[calfIdx], &knee, &kneeQuat);
	}

	// swing the whole leg so the foot points at the target
	sithPuppet_GetJointPos(pRdThing, footIdx, &foot);

	rdVector3 hipToFoot;
	rdVector_Sub3(&hipToFoot, &foot, &hip);

	// rotate the hip so the foot points at the target
	rdQuat hipQuat;
	rdQuat_BuildFromVectors(&hipQuat, &hipToFoot, &hipToTarget);
	sithPuppet_RotateSubtree(pRdThing, &pNodes[thighIdx], &hip, &hipQuat);
}

static void sithPuppet_SlantFoot(rdThing* pRdThing, int footIdx, const rdVector3* pNormal)
{
	const rdVector3* pUp = &pRdThing->parentSithThing->lookOrientation.uvec;
	flex_t cosAngle = rdVector_Dot3(pUp, pNormal);
	if (cosAngle > 0.9999f || cosAngle < 0.7f) // flat, or too steep to stand on
		return;

	// rotate the foot so it aligns with the ground normal, but only 75% of the way to avoid foot sliding
	rdQuat full, identity, slant;
	rdQuat_BuildFromVectors(&full, pUp, pNormal);
	rdQuat_Identity(&identity);
	rdQuat_Nlerp(&slant, &identity, &full, 0.75f);

	rdVector3 ankle;
	sithPuppet_GetJointPos(pRdThing, footIdx, &ankle);
	sithPuppet_RotateSubtree(pRdThing, &pRdThing->model3->hierarchyNodes[footIdx], &ankle, &slant);
}

static int sithPuppet_ResolveJoint(sithThing* pThing, int jointType, const char* pRagdollName)
{
	int numNodes = pThing->rdthing.model3->numHierarchyNodes;
	if (jointType >= 0 && jointType < JOINTTYPE_NUM_JOINTS)
	{
		int idx = pThing->animclass->bodypart_to_joint[jointType];
		if (idx >= 0 && idx < numNodes)
			return idx;
	}

	// fall back to the ragdoll definition
	sithRagdoll* pRagdoll = pThing->animclass->ragdoll;
	if (pRagdoll && pRagdollName)
	{
		int part = sithRagdoll_FindJointForBodypart(pRagdoll, pRagdollName);
		if (part >= 0)
		{
			int idx = pRagdoll->bodypart[part].nodeIdx;
			if (idx >= 0 && idx < numNodes)
				return idx;
		}
	}
	return -1;
}

static void sithPuppet_FootIK(rdThing* pRdThing)
{
	sithThing* pThing = pRdThing->parentSithThing;
	if (!pThing || &pThing->rdthing != pRdThing || !pThing->animclass || !pThing->sector)
		return;

	if (pThing->type != SITH_THING_ACTOR && pThing->type != SITH_THING_PLAYER)
		return;

	if ((pThing->thingflags & SITH_TF_DEAD) || !(pThing->attach_flags & SITH_ATTACH_WORLDSURFACE))
		return;

	// leg joints come from the ragdoll definition (otherwise I have to bring back all of the joint/pup file modifications)
	if (!pThing->animclass->ragdoll)
		return;

	// todo: cache this on load
	static const char* legNames[2][3] = {
		{ "lthigh", "lcalf", "lfoot" }, // left leg
		{ "rthigh", "rcalf", "rfoot" }, // right leg
	};

	// find the joint indices
	int legs[2][3];
	int hasLegs = 0;
	for (int i = 0; i < 2; i++)
	{
		for (int k = 0; k < 3; k++)
		{
			legs[i][k] = sithPuppet_ResolveJoint(pThing, -1, legNames[i][k]);
			if (legs[i][k] >= 0)
				hasLegs = 1;
		}
	}

	if (!hasLegs)
		return;

	int numNodes = pRdThing->model3->numHierarchyNodes;
	flex_t offsets[2] = { 0.0f, 0.0f };

	// calculate their offsets and validate the joints
	rdVector3 normals[2];
	int valid[2] = { 0, 0 };
	for (int i = 0; i < 2; i++)
	{
		valid[i] = 1;
		for (int k = 0; k < 3; k++)
		{
			if (legs[i][k] < 0 || legs[i][k] >= numNodes || pRdThing->amputatedJoints[legs[i][k]])
				valid[i] = 0;
		}

		if (valid[i])
			offsets[i] = sithPuppet_FootGroundOffset(pThing, &pRdThing->hierarchyNodeMatrices[legs[i][2]].scale, &normals[i]);
	}

	// only the legs are adjusted
	for (int i = 0; i < 2; i++)
	{
		flex_t legOffset = offsets[i];
		if (!valid[i])
			continue;

		if (stdMath_Fabs(legOffset) > 0.002f)
			sithPuppet_SolveLeg(pRdThing, legs[i][0], legs[i][1], legs[i][2], legOffset);

		sithPuppet_SlantFoot(pRdThing, legs[i][2], &normals[i]);
	}
}

// look IK
static void sithPuppet_LookIK(rdThing* pRdThing)
{
	sithThing* pThing = pRdThing->parentSithThing;
	if (!pThing || &pThing->rdthing != pRdThing || !pThing->animclass || !pThing->puppet)
		return;

	sithPuppet* pPuppet = pThing->puppet;
	if (pPuppet->lookAt.weight <= 1e-3f || (pThing->thingflags & SITH_TF_DEAD) || pThing->moveType == SITH_MT_RAGDOLL)
		return;

	// skip the player in first person
	if (sithCamera_currentCamera && (sithCamera_currentCamera->cameraPerspective & 0xFC) == 0 && pThing == sithCamera_currentCamera->primaryFocus)
		return;

	// prefer the puppet joints, fall back to the ragdoll bodyparts
	int numNodes = pRdThing->model3->numHierarchyNodes;
	int headIdx = sithPuppet_ResolveJoint(pThing, JOINTTYPE_HEAD, "head");
	int neckIdx = sithPuppet_ResolveJoint(pThing, JOINTTYPE_NECK, "neck");
	if (headIdx < 0 || headIdx >= numNodes || pRdThing->amputatedJoints[headIdx])
		return;

	if (neckIdx < 0 || neckIdx >= numNodes || neckIdx == headIdx || pRdThing->amputatedJoints[neckIdx])
		neckIdx = -1;

	const rdMatrix34* pBody = &pThing->lookOrientation;
	flex_t pitch = pPuppet->lookAt.angles.x;
	flex_t yaw = pPuppet->lookAt.angles.y;
	flex_t roll = pPuppet->lookAt.angles.z;

	// yaw around the body up axis, then pitch around the yawed right axis, then tilt around the look axis
	rdVector3 up = pBody->uvec;
	rdQuat yawQuat, pitchQuat, rollQuat, tmp, full;
	rdQuat_BuildFromAxisAngle(&yawQuat, &up, yaw);

	rdVector3 right, fwd;
	rdQuat_TransformVector(&right, &yawQuat, &pBody->rvec);
	rdQuat_BuildFromAxisAngle(&pitchQuat, &right, pitch);
	rdQuat_Mul(&tmp, &pitchQuat, &yawQuat);

	rdQuat_TransformVector(&fwd, &tmp, &pBody->lvec);
	rdQuat_BuildFromAxisAngle(&rollQuat, &fwd, roll);
	rdQuat_Mul(&full, &rollQuat, &tmp);
	rdQuat_NormalizeAcc(&full);

	rdQuat identity;
	rdQuat_Identity(&identity);

	// split the rotation between the neck and the head
	flex_t weight = pPuppet->lookAt.weight;
	flex_t neckShare = (neckIdx >= 0) ? 0.4f : 0.0f; // 40% neck rotation
	rdHierarchyNode* pNodes = pRdThing->model3->hierarchyNodes;
	rdVector3 pivot;

	if (neckIdx >= 0)
	{
		rdQuat neckQuat;
		rdQuat_Nlerp(&neckQuat, &identity, &full, neckShare * weight);
		sithPuppet_GetJointPos(pRdThing, neckIdx, &pivot);
		sithPuppet_RotateSubtree(pRdThing, &pNodes[neckIdx], &pivot, &neckQuat);
	}

	rdQuat headQuat;
	rdQuat_Nlerp(&headQuat, &identity, &full, (1.0f - neckShare) * weight);
	sithPuppet_GetJointPos(pRdThing, headIdx, &pivot);
	sithPuppet_RotateSubtree(pRdThing, &pNodes[headIdx], &pivot, &headQuat);
}

static void sithPuppet_PostBuild(rdThing* pRdThing)
{
#ifdef ANIM_BLEND_V2
	if (!jkPlayer_smoothAnims)
		return;
#endif

	sithPuppet_FootIK(pRdThing);
	sithPuppet_LookIK(pRdThing);
}

static sithThing* sithPuppet_GetLookThing(sithPuppet* pPuppet)
{
	sithThing* pTarget = pPuppet->lookAt.targetThing;
	if (!pTarget || pTarget->signature != pPuppet->lookAt.targetThingSig || pTarget->type == SITH_THING_FREE)
		return NULL;

	return pTarget;
}

void sithPuppet_SetLookThing(sithThing* pThing, sithThing* pTarget)
{
	if (!pThing || !pThing->puppet)
		return;

	if (!pTarget || pTarget == pThing)
	{
		sithPuppet_ClearLook(pThing);
		return;
	}

	pThing->puppet->lookAt.flags &= ~SITHPUPPET_LOOK_TARGETS;
	pThing->puppet->lookAt.flags |= SITHPUPPET_LOOK_THING;
	pThing->puppet->lookAt.targetThing = pTarget;
	pThing->puppet->lookAt.targetThingSig = pTarget->signature;
}

void sithPuppet_SetLookPos(sithThing* pThing, const rdVector3* pPos)
{
	if (!pThing || !pThing->puppet || !pPos)
		return;

	pThing->puppet->lookAt.flags &= ~SITHPUPPET_LOOK_TARGETS;
	pThing->puppet->lookAt.flags |= SITHPUPPET_LOOK_POS;
	pThing->puppet->lookAt.targetThing = NULL;
	rdVector_Copy3(&pThing->puppet->lookAt.targetPos, pPos);
}

void sithPuppet_ClearLook(sithThing* pThing)
{
	if (!pThing || !pThing->puppet)
		return;

	pThing->puppet->lookAt.flags = SITHPUPPET_LOOK_NONE;
	pThing->puppet->lookAt.targetThing = NULL;
}

void sithPuppet_SetLookHasCogTarget(sithThing* pThing, int bHasCogTarget)
{
	if (pThing && pThing->puppet)
	{
		if (bHasCogTarget)
			pThing->puppet->lookAt.flags |= SITHPUPPET_LOOK_HAS_COG_TARGET;
		else
			pThing->puppet->lookAt.flags &= ~SITHPUPPET_LOOK_HAS_COG_TARGET;
	}
}

static void sithPuppet_GetEyePos(sithThing* pThing, rdVector3* pOut)
{
	rdVector_Copy3(pOut, &pThing->position);
	if (pThing->type == SITH_THING_ACTOR || pThing->type == SITH_THING_PLAYER)
		rdVector_MultAcc3(pOut, &pThing->lookOrientation.uvec, pThing->actorParams.eyeOffset.z);
}

static sithThing* sithPuppet_FindNearbyLookThing(sithThing* pThing, int typeMask, flex_t range, flex_t fovH, flex_t fovY)
{
	if (!pThing->sector)
		return NULL;

	rdVector3 eye;
	sithPuppet_GetEyePos(pThing, &eye);

	rdMatrix34 view = pThing->lookOrientation;
	rdVector_Copy3(&view.scale, &eye);

	sithThing* pTargets[8];
	int numTargets = sithAI_FirstThingInView(pThing->sector, &view, fovH, fovY, 8, pTargets, typeMask, range);

	sithThing* pBest = NULL;
	flex_t bestDist = range;
	for (int i = 0; i < numTargets; i++)
	{
		sithThing* pOther = pTargets[i];
		if (pOther == pThing)
			continue;

		flex_t dist = rdVector_Dist3(&pOther->position, &eye);
		if (dist >= bestDist)
			continue;

		rdVector3 errDir;
		flex_t errDist;
		if (sithAI_CheckSightThing(pThing, &eye, pOther, -1.0f, range, 0.0f, &errDir, &errDist) != 0)
			continue;

		bestDist = dist;
		pBest = pOther;
	}
	return pBest;
}

void sithPuppet_UpdateLookTarget(sithThing* pThing)
{
	sithPuppet* pPuppet = pThing->puppet;
	if (!pPuppet || (pPuppet->lookAt.flags & SITHPUPPET_LOOK_HAS_COG_TARGET))
		return;

	if (pThing->type == SITH_THING_ACTOR && pThing->controlType == SITH_CT_AI && pThing->actor)
	{
		sithActor* pActor = pThing->actor;
		if (pActor->pDistractor && pActor->field_1F4 == 0 && (pActor->flags & SITHAI_MODE_SLEEPING) == 0)
		{
			sithPuppet_SetLookThing(pThing, pActor->pDistractor);
		}
		else if ((pActor->flags & (SITHAI_MODE_TURNING | SITHAI_MODE_MOVING)) && !rdVector_IsZero3(&pActor->lookVector))
		{
			rdVector3 pos;
			sithPuppet_GetEyePos(pThing, &pos);
			rdVector_Add3Acc(&pos, &pActor->lookVector);
			sithPuppet_SetLookPos(pThing, &pos);
		}
		else
		{
			// no distractor, look at the nearest player instead
			// todo: do we want them to look at hostile enemies too?
			if ((((jkPlayer_currentTickIdx & 0xFF) + (pThing->thingIdx & 0xFF)) & 7) != 0) // todo: we should have a macro or something for this...
				return;

			sithThing* pTarget = sithPuppet_FindNearbyLookThing(pThing, 1 << SITH_THING_PLAYER, 0.5f, 120.0f, 90.0f);
			if (pTarget)
				sithPuppet_SetLookThing(pThing, pTarget);
			else
				sithPuppet_ClearLook(pThing);
		}
	}
	else if (pThing->type == SITH_THING_PLAYER)
	{
		// the view pitch is already handled by the eyePYR joints, so only look at nearby things
		if ((((jkPlayer_currentTickIdx & 0xFF) + (pThing->thingIdx & 0xFF)) & 7) != 0)
			return;

		sithThing* pTarget = sithPuppet_FindNearbyLookThing(pThing, (1 << SITH_THING_ACTOR) | (1 << SITH_THING_PLAYER), 0.5f, 120.0f, 90.0f);
		if (pTarget)
			sithPuppet_SetLookThing(pThing, pTarget);
		else
			sithPuppet_ClearLook(pThing);
	}
}

void sithPuppet_TickLook(sithThing* pThing, flex_t deltaSeconds)
{
	sithPuppet* pPuppet = pThing->puppet;
	if (!pPuppet)
		return;

	rdVector3 targetAngles = { 0.0f, 0.0f, 0.0f };
	flex_t targetWeight = 0.0f;

	rdVector3 targetPos;
	int hasTarget = 0;
	if (pPuppet->lookAt.flags & SITHPUPPET_LOOK_THING)
	{
		sithThing* pTarget = sithPuppet_GetLookThing(pPuppet);
		if (pTarget)
		{
			sithPuppet_GetEyePos(pTarget, &targetPos);
			hasTarget = 1;
		}
		else
		{
			sithPuppet_ClearLook(pThing);
		}
	}
	else if (pPuppet->lookAt.flags & SITHPUPPET_LOOK_POS)
	{
		targetPos = pPuppet->lookAt.targetPos;
		hasTarget = 1;
	}

	if (hasTarget && !(pThing->thingflags & SITH_TF_DEAD))
	{
		rdVector3 eye, dir, localDir, angles;
		sithPuppet_GetEyePos(pThing, &eye);
		rdVector_Sub3(&dir, &targetPos, &eye);
		if (rdVector_Normalize3Acc(&dir) > 0.01f)
		{
			rdMatrix34 invMat;
			rdMatrix_InvertOrtho34(&invMat, &pThing->lookOrientation);
			rdMatrix_TransformVector34(&localDir, &dir, &invMat);
			rdVector_ExtractAngle(&localDir, &angles);

			if (stdMath_Fabs(angles.y) <= LOOKIK_MAX_TARGET_YAW)
			{
				targetAngles.x = stdMath_Clamp(angles.x, pThing->actorParams.minHeadPitch, pThing->actorParams.maxHeadPitch);
				targetAngles.y = stdMath_Clamp(angles.y, -LOOKIK_MAX_YAW, LOOKIK_MAX_YAW);
				targetAngles.z = -targetAngles.y * LOOKIK_TILT_SCALE;
				targetWeight = 1.0f;
			}
		}
	}

	// ease toward the target, keeping the last angles while fading out
	flex_t w = stdMath_Clamp(LOOKIK_SPEED * deltaSeconds, 0.0f, 1.0f);
	if (targetWeight > 0.0f)
	{
		pPuppet->lookAt.angles.x += (targetAngles.x - pPuppet->lookAt.angles.x) * w;
		pPuppet->lookAt.angles.y += (targetAngles.y - pPuppet->lookAt.angles.y) * w;
		pPuppet->lookAt.angles.z += (targetAngles.z - pPuppet->lookAt.angles.z) * w;
	}
	pPuppet->lookAt.weight += (targetWeight - pPuppet->lookAt.weight) * w;
}
#endif

int sithPuppet_Startup()
{
    sithPuppet_hashtable = stdHashTable_New(64);
    sithPuppet_keyframesHashtable = stdHashTable_New(256);

    if ( sithPuppet_hashtable && sithPuppet_keyframesHashtable )
    {
        sithPuppet_animNamesToIdxHashtable = stdHashTable_New(SITHPUPPET_NUMANIMS * 2);
        for (int i = 1; i < SITHPUPPET_NUMANIMS; i++)
        {
            stdHashTable_SetKeyVal(sithPuppet_animNamesToIdxHashtable, sithPuppet_animNames[i], (void *)(intptr_t)i);
        }
#ifdef PUPPET_PHYSICS
        rdPuppet_pPostBuildFn = sithPuppet_PostBuild;
#endif
#ifdef ANIMCLASS_NAMES
		sithPuppet_jointNamesToIdxHashtable = stdHashTable_New(JOINTTYPE_NUM_JOINTS * 2);
		for (int i = 0; i < JOINTTYPE_NUM_JOINTS; i++)
		{
			stdHashTable_SetKeyVal(sithPuppet_jointNamesToIdxHashtable, sithPuppet_jointNames[i], (void*)(intptr_t)(i + 1));
		}
#endif
        return 1;
    }
    else
    {
        stdPrintf(pSithHS->errorPrint, ".\\Engine\\sithPuppet.c", 163, "Could not allocate memory of puppets.\n", 0, 0, 0, 0);
        return 0;
    }
}

void sithPuppet_Shutdown()
{
    if ( sithPuppet_hashtable )
    {
        stdHashTable_Free(sithPuppet_hashtable);
        sithPuppet_hashtable = 0;
    }
    if ( sithPuppet_keyframesHashtable )
    {
        stdHashTable_Free(sithPuppet_keyframesHashtable);
        sithPuppet_keyframesHashtable = 0;
    }
    if ( sithPuppet_animNamesToIdxHashtable )
    {
        stdHashTable_Free(sithPuppet_animNamesToIdxHashtable);
        sithPuppet_animNamesToIdxHashtable = 0;
    }
#ifdef ANIMCLASS_NAMES
	if (sithPuppet_jointNamesToIdxHashtable)
	{
		stdHashTable_Free(sithPuppet_jointNamesToIdxHashtable);
		sithPuppet_jointNamesToIdxHashtable = 0;
	}
#endif
}

sithPuppet* sithPuppet_NewEntry(sithThing *thing)
{
    sithPuppet *v1; // edi
    sithSector *sector; // eax
    sithPuppet *result; // eax

    v1 = (sithPuppet *)pSithHS->alloc(sizeof(sithPuppet));
    thing->puppet = v1;

    if ( !v1 )
	{
        thing->animclass = 0;
		return NULL;  // Added
	}

    _memset(v1, 0, sizeof(sithPuppet));
    sector = thing->sector;
    if ( sector && (sector->flags & SITH_SECTOR_UNDERWATER) != 0 )
    {
        result = thing->puppet;
        result->field_4 = 1;
        result->otherTrack = -1;
        result->field_18 = -1;
        result->currentTrack = -1;
    }
    else
    {
        result = thing->puppet;
        result->field_4 = 0;
        result->otherTrack = -1;
        result->field_18 = -1;
        result->currentTrack = -1;
    }
#ifdef ANIM_BLEND_V2
	result->locoTrack = -1;
#endif
    return result;
}

void sithPuppet_FreeEntry(sithThing *puppet)
{
    if ( puppet->puppet )
    {
        pSithHS->free(puppet->puppet);
        puppet->puppet = 0;
    }
}

void sithPuppet_sub_4E4760(sithThing *thing, int a2)
{
    sithPuppet *puppet; // eax

    if ( thing->animclass )
    {
        puppet = thing->puppet;
        if ( puppet )
        {
            if ( puppet->field_4 != a2 )
            {
                puppet->field_4 = a2;
                puppet->majorMode = puppet->field_0 + 3 * a2;
#ifdef ANIM_BLEND_V2
				puppet->locoTrack = -1;
#endif
            }
        }
    }
}

// MOTS altered
int sithPuppet_PlayMode(sithThing *thing, signed int anim, rdPuppetTrackCallback_t callback)
{
    sithAnimclass *v4; // ebx
    sithPuppet *v6; // edx
    sithAnimclassEntry *v7; // eax
    rdKeyframe *keyframe; // ebx
    int flags; // ebp
    int v10; // eax
    rdPuppet *v11; // ecx
    signed int result; // eax
    int highPri; // [esp+14h] [ebp+4h]
    int lowPri; // [esp+18h] [ebp+8h]

    v4 = thing->animclass;
    if ( !v4 )
        return -1;
    if ( anim < 0 )
        return -1;
    if ( anim >= SITHPUPPET_NUMANIMS )
        return -1;
    v6 = thing->puppet;
    v7 = &v4->modes[v6->majorMode].keyframe[anim];
    keyframe = v7->keyframe;
    if ( !v7->keyframe )
        return -1;
    flags = v7->flags;
    lowPri = v7->lowPri;
    highPri = v7->highPri;
    if ( anim != SITH_ANIM_FIDGET && anim != SITH_ANIM_FIDGET2 )
    {
        v6->animStartedMs = sithTime_curMs;
        v10 = v6->currentTrack;
        if ( v10 >= 0 )
        {
            v11 = thing->rdthing.puppet;
            if ( v11->tracks[v10].keyframe )
                rdPuppet_ResetTrack(v11, v10);
            thing->puppet->currentTrack = -1;
        }
    }
    
    result = sithPuppet_StartKey(thing->rdthing.puppet, keyframe, lowPri, highPri, flags, callback);
    if ( result < 0 )
        return -1;
    return result;
}

int sithPuppet_StartKey(rdPuppet *puppet, rdKeyframe *keyframe, int a3, int a4, int a5, rdPuppetTrackCallback_t callback)
{
    int v6; // ecx
    int trackNum; // esi
    signed int result; // eax

    v6 = 1;
	if ( (a5 & SITHANIMCLASS_ENTRY_REUSE) != 0 )
    {
        trackNum = 0;
        while ( puppet->tracks[trackNum].keyframe != keyframe )
        {
            ++trackNum;
            if ( trackNum >= 4 )
                goto LABEL_8;
        }
        rdPuppet_unk(puppet, trackNum);
        v6 = 0;
    }
    else
    {
        trackNum = a5;
    }
LABEL_8:
    if ( v6 )
    {
        trackNum = rdPuppet_AddTrack(puppet, keyframe, a3, a4);
        if ( trackNum < 0 )
            return -1;
    }
    if ( callback )
        rdPuppet_SetCallback(puppet, trackNum, callback);
    else
        rdPuppet_SetCallback(puppet, trackNum, sithPuppet_DefaultCallback);
	if ( (a5 & SITHANIMCLASS_ENTRY_REMOVE_AT_END) != 0 )
    {
		rdPuppet_SetStatus(puppet, trackNum, RDPUPPET_TRACK_REMOVE_AT_END);
    }
	else if ( (a5 & SITHANIMCLASS_ENTRY_FADE_AT_END) != 0 )
    {
		rdPuppet_SetStatus(puppet, trackNum, RDPUPPET_TRACK_FADE_AT_END);
    }
	else if ( (a5 & SITHANIMCLASS_ENTRY_HOLD_AT_END) != 0 )
    {
		rdPuppet_SetStatus(puppet, trackNum, RDPUPPET_TRACK_HOLD_AT_END);
    }
	if ( (a5 & SITHANIMCLASS_ENTRY_VELOCITY) != 0 )
        rdPuppet_SetTrackSpeed(puppet, trackNum, 0.0);
	if ( (a5 & SITHANIMCLASS_ENTRY_NO_FADE) != 0 )
        rdPuppet_PlayTrack(puppet, trackNum);
    else
        rdPuppet_FadeInTrack(puppet, trackNum, 0.1);
    result = trackNum;
    puppet->tracks[trackNum].field_130 = ((playerThingIdx + 1) << 16) | (uint16_t)(trackNum + 1);
    return result;
}

void sithPuppet_ResetTrack(sithThing *puppet)
{
    unsigned int trackNum; // esi
    sithPuppet *v2; // eax

	// todo: should we reset the locomotion tracks here too?
    for ( trackNum = 0; trackNum < RDPUPPET_NUM_TRACKS; ++trackNum )
        rdPuppet_ResetTrack(puppet->rdthing.puppet, trackNum);
    v2 = puppet->puppet;
    v2->playingAnim = NULL;
    v2->otherTrack = -1;
    v2->field_18 = -1;
    v2->currentTrack = -1;
}

// MOTS altered?
void sithPuppet_Tick(sithThing *thing, flex_t deltaSeconds)
{
    flex_d_t v3; // st7
    sithPuppet *v4; // eax
    sithAnimclassEntry *v5; // ecx
    int v6; // ecx
    flex_d_t v8; // st7
    char v9; // c0
    sithPuppet *v10; // eax
    flex_d_t v11; // st7
    sithAnimclass *v12; // edx
    sithAnimclassEntry *v13; // eax
    int v14; // eax
    sithAnimclass *v17; // edx
    sithAnimclassEntry *v18; // eax
    int v19; // eax
    rdMatrix34 *v20; // eax
    rdMatrix34 *v23; // ecx
    flex_t *v27; // eax
    int i; // edx
    flex_t v31; // [esp+0h] [ebp-18h]
    rdVector3 a1a; // [esp+Ch] [ebp-Ch] BYREF
    flex_t thinga; // [esp+1Ch] [ebp+4h]
    flex_t a2a; // [esp+20h] [ebp+8h]

    if ( thing->animclass && thing->puppet && thing->rdthing.puppet && (g_debugmodeFlags & DEBUGFLAG_NO_PUPPETS) == 0 )
    {
        if ( thing->moveType == SITH_MT_PHYSICS )
        {
			v3 = sithPuppet_sub_4E4380(thing);
			v4 = thing->puppet;
			v5 = v4->playingAnim;
#ifdef ANIM_BLEND_V2
			if (jkPlayer_smoothAnims && v4->locoTrack >= 0)
			{
				// the dominant locomotion track is advanced by distance/velocity, the others follow
				flex_t dist = stdMath_Fabs(v3 * deltaSeconds) * 280.0f;
				rdPuppet_AdvanceTrack(thing->rdthing.puppet, v4->locoTrack, dist);
				sithPuppet_SyncLocomotion(thing, v4->locoTrack);
			}
			else
#endif
			if ( v5 )
			{
				if ( (v5->flags & SITHANIMCLASS_ENTRY_VELOCITY) != 0 )
				{
					v6 = v4->otherTrack;
					if ( v6 >= 0 )
					{
						thinga = v3 * deltaSeconds;
						v8 = thinga;
						if ( v8 < 0.0 )
							v8 = -v8;
						v31 = v8 * 280.0;
						rdPuppet_AdvanceTrack(thing->rdthing.puppet, v6, v31);
					}
				}
			}
			sithPuppet_FidgetAnim(thing);
        }
	#ifdef PUPPET_PHYSICS
	#ifdef ANIM_BLEND_V2
		if(jkPlayer_smoothAnims)
	#endif
		if ((thing->type == SITH_THING_ACTOR || thing->type == SITH_THING_PLAYER))
		{
			sithPuppet_UpdateLookTarget(thing);
			sithPuppet_TickLook(thing, deltaSeconds);
		}
	#endif
        if ( rdPuppet_UpdateTracks(thing->rdthing.puppet, deltaSeconds) && thing->moveType == SITH_MT_PATH )
        {
            rdVector_Zero3(&thing->lookOrientation.scale);
            thing->rdthing.field_18 = 0;
            rdPuppet_BuildJointMatrices(&thing->rdthing, &thing->lookOrientation);
            v20 = thing->rdthing.hierarchyNodeMatrices;
            thing->rdthing.field_18 = 1;
            rdVector_Add3(&a1a, &thing->trackParams.moveFrameOrientation.scale, &v20->scale);
            rdVector_Sub3Acc(&a1a, &thing->position);
            if (!rdVector_IsZero3(&a1a))
            {
                a2a = rdVector_Normalize3Acc(&a1a);
                sithCollision_UpdateThingCollision(thing, &a1a, a2a, 0);
            }
            v23 = thing->rdthing.hierarchyNodeMatrices;
            rdVector_Sub3(&a1a, &thing->position, &v23->scale);
            for ( i = thing->rdthing.model3->numHierarchyNodes; i != 0; i--)
            {
                rdVector_Add3Acc(&v23->scale, &a1a);
                v23++;
            }
        }
    }
}

flex_t sithPuppet_sub_4E4380(sithThing *thing)
{
    flex_d_t v2; // st7
    int v3; // ecx
    flex_d_t v5; // st6
    char missing_1; // c0
    flex_d_t v8; // st5
    char missing_2; // c0
    sithSector *v10 = NULL; // eax
    sithAnimclass *v11 = NULL; // ebp
    sithPuppet *v12 = NULL; // eax
    flex_d_t v14; // st6
    char missing_3; // c0
    int anim; // ecx
    sithPuppet *v18 = NULL; // edx
    sithAnimclassEntry *v19 = NULL; // edi
    int v20; // eax
    flex_t v23; // [esp+10h] [ebp-10h]
    rdVector3 a1a; // [esp+14h] [ebp-Ch] BYREF
    flex_t thinga; // [esp+24h] [ebp+4h]

    v23 = 0.5;
	rdVector_Zero3(&a1a); // Added: was read uninitialized when not moving
    if ( !thing->sector
      || rdVector_IsZero3(&thing->physicsParams.vel) )
    {
        v2 = 0.0;
        thinga = 0.0;
        v3 = 0;
    }
    else
    {
        rdMatrix_TransformVector34Acc_0(&a1a, &thing->physicsParams.vel, &thing->lookOrientation);
        if ( thing->attach_flags || (thing->physicsParams.physflags & SITH_PF_FLY) != 0 || (thing->sector->flags & SITH_ANIM_WALK) != 0 )
        {
            v2 = a1a.y;
            v5 = stdMath_Fabs(a1a.y);
            v8 = stdMath_Fabs(a1a.x);

            if ( v5 <= v8 )
            {
                v3 = 0;
                thinga = a1a.x;
            }
            else
            {
                v3 = SITH_ANIM_STAND;
                thinga = a1a.y;
            }
        }
        else
        {
            v2 = a1a.y;
            thinga = thing->physicsParams.vel.z;
            v3 = SITH_ANIM_WALK;
        }
    }

    if ( thing->sector && (thing->sector->flags & SITH_SECTOR_UNDERWATER) != 0 )
    {
        v11 = thing->animclass;
        if ( v11 )
        {
            v12 = thing->puppet;
            if ( v12 )
            {
                if ( v12->field_4 != SITH_ANIM_STAND )
                {
                    v12->field_4 = SITH_ANIM_STAND;
                    v12->majorMode = v12->field_0 + 3;
#ifdef ANIM_BLEND_V2
					v12->locoTrack = -1;
#endif
                }
            }
        }
    }
    else
    {
        if ( thing->type == SITH_THING_PLAYER )
            v23 = 1.0;
        v11 = thing->animclass;
        if ( v11 )
        {
            if ( thing->puppet )
            {
                if ( thing->puppet->field_4 )
                {
                    thing->puppet->field_4 = 0;
                    thing->puppet->majorMode = thing->puppet->field_0;
#ifdef ANIM_BLEND_V2
					thing->puppet->locoTrack = -1;
#endif
                }
            }
        }
        if ( thing->moveType == SITH_ANIM_STAND && thing->attach_flags && (thing->physicsParams.physflags & (SITH_PF_200000|SITH_PF_CROUCHING)) )
        {
            if ( v3 == SITH_ANIM_STAND && thinga < 0.0 )
                anim = SITH_ANIM_CROUCHBACK;
            else
                anim = SITH_ANIM_CROUCHFORWARD;
            goto LABEL_51;
        }
    }
    v14 = thinga;
    if ( v14 < 0.0 )
        v14 = -v14;
    if ( v14 <= 0.02 )
    {
        if ( thing->controlType == SITH_CT_AI && thing->actor )
        {
            thinga = 0.2;
            anim = (thing->actor->flags & SITHAI_MODE_TURNING) != 0 ? SITH_ANIM_TURNLEFT : SITH_ANIM_STAND;
        }
        else
        {
            thinga = thing->physicsParams.angVel.y * 0.0002;
#ifdef ANIM_BLEND_V2
			// don't throttle when smooth anims is on
			if ( !jkPlayer_smoothAnims )
#endif
            if ( (((jkPlayer_currentTickIdx & 0xFF) + (thing->thingIdx & 0xFF)) & 3) != 0 )
                return thinga;
            if ( thinga >= -0.01 )
            {
                anim = SITH_ANIM_TURNRIGHT;
                if ( thinga <= 0.01 )
                    anim = SITH_ANIM_STAND;
            }
            else
            {
                anim = SITH_ANIM_TURNLEFT;
            }
        }
    }
    else if ( v3 )
    {
        if ( v3 == SITH_SECTOR_NOGRAVITY )
        {
            if ( thinga >= 0.0 )
            {
                if ( thinga < (flex_d_t)v23 )
                    anim = SITH_ANIM_WALK;
                else
                    anim = SITH_ANIM_RUN;
            }
            else
            {
                anim = SITH_ANIM_WALKBACK;
            }
        }
        else if ( thinga <= 0.0 )
        {
            if ( thinga <= -3.0 )
                anim = SITH_ANIM_FALL;
            else
                anim = SITH_ANIM_DROP;
        }
        else if ( v2 <= 0.02 )
        {
            anim = SITH_ANIM_RISING;
        }
        else
        {
            anim = SITH_ANIM_LEAP;
        }
    }
    else if ( thinga <= 0.0 )
    {
        anim = SITH_ANIM_STRAFELEFT;
    }
    else
    {
        anim = SITH_ANIM_STRAFERIGHT;
    }
LABEL_51:
#ifdef ANIM_BLEND_V2
	if (sithPuppet_UpdateLocomotion(thing, anim, &a1a))
		return thinga;
#endif
    v18 = thing->puppet;
    v18->currentAnimation = anim;
    v19 = &v11->modes[v18->majorMode].keyframe[anim];
    if ( v19 != v18->playingAnim )
    {
        if ( anim == SITH_ANIM_FALL )
        {
            if ( (thing->thingflags & SITH_TF_DEAD) != 0 || (thing->actorParams.typeflags & SITH_AF_SCREAMING) != 0 )
                goto LABEL_60;
            sithSoundClass_ThingPlaySoundclass4(thing, SITH_SC_FALLING);
            v20 = thing->actorParams.typeflags | SITH_AF_SCREAMING;
        }
        else
        {
            if ( (thing->actorParams.typeflags & SITH_AF_SCREAMING) == 0 )
            {
LABEL_60:
                sithPuppet_sub_4E4A20(thing, v19);
                return thinga;
            }
            sithSoundClass_ThingPauseSoundclass(thing, SITH_SC_FALLING);
            v20 = thing->actorParams.typeflags & ~SITH_AF_SCREAMING;
        }
        thing->actorParams.typeflags = v20;
        goto LABEL_60;
    }
    return thinga;
}

void sithPuppet_sub_4E4A20(sithThing *thing, sithAnimclassEntry *animClass)
{
    rdPuppet *rdPup; // ecx
    sithPuppet *sithPup; // esi
    rdKeyframe **v4; // eax
    int v5; // eax
    int v6; // eax
    rdPuppet *v7; // ecx

    rdPup = thing->rdthing.puppet;
    if ( rdPup && thing->animclass )
    {
        sithPup = thing->puppet;
        v4 = &sithPup->playingAnim->keyframe;
        if ( !v4 || *v4 != animClass->keyframe )
        {
            sithPup->animStartedMs = sithTime_curMs;
            v5 = sithPup->currentTrack;
            if ( v5 >= 0 )
            {
                if ( rdPup->tracks[v5].keyframe )
				{
#ifdef ANIM_BLEND_V2
					if (jkPlayer_smoothAnims)
						rdPuppet_ReleaseTrack(rdPup, v5, 0.1); // fade instead of pop
					else
						rdPuppet_ResetTrack(rdPup, v5);
#else
                    rdPuppet_ResetTrack(rdPup, v5);
#endif
				}

                sithPup = thing->puppet;
                sithPup->currentTrack = -1;
            }
            v6 = sithPup->otherTrack;
            if ( v6 >= 0 )
            {
                v7 = thing->rdthing.puppet;
                if ( v7->tracks[v6].keyframe )
                    rdPuppet_FadeOutTrack(v7, v6, 0.1);
                sithPup = thing->puppet;
                sithPup->otherTrack = -1;
            }
            if ( animClass->keyframe )
            {
                sithPup = thing->puppet;
                sithPup->otherTrack = sithPuppet_StartKey(
                                          thing->rdthing.puppet,
                                          animClass->keyframe,
                                          animClass->lowPri,
                                          animClass->highPri,
                                          animClass->flags,
                                          sithPuppet_DefaultCallback);
            }
        }
        sithPup->playingAnim = animClass;
    }
}

// MOTS altered
void sithPuppet_DefaultCallback(sithThing *thing, int32_t track, uint32_t markerID)
{
    uint32_t soundToPlay_base; // edi
    int v10; // eax

    uint32_t v3 = 0;
    switch (markerID)
    {
        case MARKER_STOP:
            if (thing->puppet)
            {
                if ( track == thing->puppet->currentTrack )
					thing->puppet->currentTrack = -1;
            }
            return;
        case MARKER_WALK_LEFT:
        case MARKER_WALK_RIGHT:
        case MARKER_RUN_LEFT:
        case MARKER_RUN_RIGHT:
            if ( thing->rdthing.puppet->tracks[track].playSpeed < 0.5 )
                return;

            if ( (thing->thingflags & SITH_TF_DEAD) != 0 )
                return;

            if ( thing->type == SITH_THING_CORPSE )
                return;

            if ( !thing->attach_flags || !thing->soundclass )
                return;
            soundToPlay_base = markerID - 1;
            if (markerID - 1 > 1 )
                soundToPlay_base = markerID - 6;
            if ( !(thing->attach_flags & SITH_ATTACH_THINGSURFACE) )
            {
                v10 = thing->attachedSurface->surfaceFlags;
                if ( (v10 & (SITH_SURFACE_VERYDEEPWATER|SITH_SURFACE_EARTH|SITH_SURFACE_PUDDLE|SITH_SURFACE_WATER|SITH_SURFACE_METAL)) != 0 )
                {
                    if ( (v10 & SITH_SURFACE_METAL) != 0 )
					{
						sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + SITH_SC_LWALKMETAL));
						return;
					}
                    if ( (v10 & SITH_SURFACE_WATER) != 0 )
                    {
                        sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + SITH_SC_LWALKWATER));
                        return;
                    }
                    if ( (v10 & SITH_SURFACE_PUDDLE) != 0 )
                    {
                        sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + SITH_SC_LWALKPUDDLE));
                        return;
                    }
                    v3 = (~v10 & SITH_SURFACE_EARTH | (unsigned int)SITH_SURFACE_200000) >> 19;
                }
            }
            else
            {
                if ( (thing->attachedThing->thingflags & SITH_TF_METAL) != 0 )
                {
                    sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + SITH_SC_LWALKMETAL));
                    return;
                }
                if ( (thing->attachedThing->thingflags & SITH_TF_EARTH) != 0 )
                {
                    sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + SITH_SC_LWALKEARTH));
                    return;
                }
            }
            sithSoundClass_PlayModeRandom(thing, (soundToPlay_base + 4 * v3 + 6));
            return;
        case MARKER_AI_FIRE:
            if ( thing->controlType == SITH_CT_AI )
            {
                if (thing->actor)
                    sithAI_FireWeapon(thing->actor, 0.0, 0.0, 0.0, thing->actor->field_264, thing->actor->field_26C, thing->actor->field_268);
            }
            return;
        case MARKER_ENABLE_SABER_DAMAGE:
            thing->jkFlags |= JKFLAG_SABERDAMAGE;
            return;
        case MARKER_DISABLE_SABER_DAMAGE:
            thing->jkFlags &= ~JKFLAG_SABERDAMAGE;
            return;
        case MARKER_SWIM_LEFT:
            if ( thing->rdthing.puppet->tracks[track].playSpeed >= 0.5 && thing->soundclass )
            {
                if ( (thing->physicsParams.physflags & SITH_PF_WATERSURFACE) != 0 )
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_LSWIMSURFACE);
                else
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_LSWIMUNDER);
            }
            return;
        case MARKER_TREAD_WATER:
            if ( thing->rdthing.puppet->tracks[track].playSpeed >= 0.5 && thing->soundclass )
            {
                if ( (thing->physicsParams.physflags & SITH_PF_WATERSURFACE) != 0 )
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_TREADSURFACE);
                else
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_TREADUNDER);
            }
            return;
        case MARKER_CORPSE_HIT:
            if ( thing->rdthing.puppet->tracks[track].playSpeed >= 0.5 && thing->attach_flags )
			#ifdef PUPPET_PHYSICS
				if (thing->moveType != SITH_MT_RAGDOLL || !thing->ragdoll) // let the physics system handle this
					sithSoundClass_PlayModeRandom(thing, SITH_SC_CORPSEHIT);
			
			// trigger ragdolls when the corpse hit occurs
				if (thing->type == SITH_THING_ACTOR || thing->type == SITH_THING_PLAYER)
				{
					if (thing->animclass && thing->animclass->ragdoll)
						thing->moveType = SITH_MT_RAGDOLL;
				}
			#else
				sithSoundClass_PlayModeRandom(thing, SITH_SC_CORPSEHIT);
            #endif
			return;
        case MARKER_JUMP_LOW:
            if ( thing->attach_flags )
            {
                sithPlayerActions_JumpWithVel(thing, 1.0);
				if (thing->controlType == SITH_CT_AI)
					thing->actor->flags |= SITH_AF_CAN_ROTATE_HEAD;
			}
            return;
        case MARKER_JUMP_HIGH:
            if ( thing->attach_flags )
            {
                sithPlayerActions_JumpWithVel(thing, 2.0);
                if (thing->controlType == SITH_CT_AI )
					thing->actor->flags |= SITH_AF_CAN_ROTATE_HEAD;
            }
            return;
        case MARKER_SWIM_RIGHT:
            if ( thing->rdthing.puppet->tracks[track].playSpeed >= 0.5 && thing->soundclass )
            {
                if ( (thing->physicsParams.physflags & SITH_PF_WATERSURFACE) != 0 )
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_RSWIMSURFACE);
                else
                    sithSoundClass_PlayModeRandom(thing, SITH_SC_RSWIMUNDER);
            }
            return;
        case MARKER_RESET_SABER_DAMAGE:
            thing->jkFlags |= JKFLAG_SABERDAMAGERESET;
            return;

			// MoTS added
        case MARKER_AI_LEAP:
            if (!Main_bMotsCompat)
				return;

            if ((thing->controlType == SITH_CT_AI) && thing->actor)
                sithAI_Leap(thing->actor, 0.0, 0.0, 0.0, thing->actor->field_26C, thing->actor->field_264, thing->actor->field_268);

            return;
        case MARKER_AI_CHARGE:
            if (!Main_bMotsCompat)
				return;

            if ((thing->controlType == SITH_CT_AI) && thing->actor)
                sithAI_FUN_0053a520(thing->actor, 0.0, 0.0, 0.0, thing->actor->field_26C, thing->actor->field_264, thing->actor->field_268);

            return;
        default:
            return;
    }
}

int sithPuppet_StopKey(rdPuppet *pupper, int track, flex_t a3)
{
    if ( !pupper->tracks[track].keyframe )
        return 0;
    if ( a3 <= 0.0 )
        rdPuppet_ResetTrack(pupper, track);
    else
        rdPuppet_FadeOutTrack(pupper, track, a3);
    return 1;
}

void sithPuppet_SetArmedMode(sithThing *thing, int mode)
{
    sithPuppet *v2; // ecx

    if ( thing->animclass )
    {
        v2 = thing->puppet;
        v2->field_0 = mode;
        v2->majorMode = mode + 2 * v2->field_4 + v2->field_4;
#ifdef ANIM_BLEND_V2
		v2->locoTrack = -1;
#endif
    }
}

void sithPuppet_FidgetAnim(sithThing *pThing)
{
    sithPuppet *puppet; // eax
    flex_d_t v2; // st7
    sithAnimclass *v3; // edx
    sithAnimclassEntry *v4; // eax
    int v5; // eax
    sithPuppet *v6; // esi
    unsigned int v7; // edx
    sithAnimclass *v8; // edx
    sithAnimclassEntry *v9; // eax
    int v10; // eax

    puppet = pThing->puppet;
    if ( puppet->currentTrack < 0 && puppet->currentAnimation == 1 && (flex_d_t)(unsigned int)puppet->animStartedMs - -30000.0 < (flex_d_t)sithTime_curMs )
    {
        v2 = _frand();
        if ( v2 >= 0.3 )
        {
            if ( v2 < 0.6 )
            {
                v8 = pThing->animclass;
                if ( !v8
                  || (v9 = &v8->modes[pThing->puppet->majorMode].keyframe[SITH_ANIM_FIDGET2], !v9->keyframe)
                  || (v10 = sithPuppet_StartKey(
                                pThing->rdthing.puppet,
                                v9->keyframe,
                                v9->lowPri,
                                v9->highPri,
                                v8->modes[pThing->puppet->majorMode].keyframe[SITH_ANIM_FIDGET2].flags,
                                0),
                      v10 < 0) )
                {
                    v10 = -1;
                }
                pThing->puppet->currentTrack = v10;
            }
        }
        else
        {
            v3 = pThing->animclass;
            if ( !v3
              || (v4 = &v3->modes[pThing->puppet->majorMode].keyframe[SITH_ANIM_FIDGET], !v4->keyframe)
              || (v5 = sithPuppet_StartKey(
                           pThing->rdthing.puppet,
                           v4->keyframe,
                           v4->lowPri,
                           v4->highPri,
                           v3->modes[pThing->puppet->majorMode].keyframe[SITH_ANIM_FIDGET].flags,
                           0),
                  v5 < 0) )
            {
                v5 = -1;
            }
            v6 = pThing->puppet;
            v7 = sithTime_curMs;
            v6->currentTrack = v5;
            v6->animStartedMs = v7;
        }
    }
}

void sithPuppet_resetidk(sithThing *pThing)
{
    sithPuppet *puppet; // eax
    int v2; // eax
    rdPuppet *v3; // ecx

    puppet = pThing->puppet;
    puppet->animStartedMs = sithTime_curMs;
    v2 = puppet->currentTrack;
    if ( v2 >= 0 )
    {
        v3 = pThing->rdthing.puppet;
        if ( v3->tracks[v2].keyframe )
            rdPuppet_ResetTrack(v3, v2);
        pThing->puppet->currentTrack = -1;
    }
}

void sithPuppet_advanceidk(sithThing *pThing, flex_t a2)
{
    flex_d_t v3; // st7
    sithPuppet *puppet; // eax
    sithAnimclassEntry *v5; // ecx
    int v6; // ecx
    flex_d_t v8; // st7
    flex_t a3; // [esp+0h] [ebp-8h]
    flex_t thinga; // [esp+Ch] [ebp+4h]

    v3 = sithPuppet_sub_4E4380(pThing);
    puppet = pThing->puppet;
    v5 = puppet->playingAnim;
    if ( v5 )
    {
		if ( (v5->flags & SITHANIMCLASS_ENTRY_VELOCITY) != 0 )
        {
            v6 = puppet->otherTrack;
            if ( v6 >= 0 )
            {
                thinga = v3 * a2;
                v8 = thinga;
                if ( v8 < 0.0 )
                    v8 = -v8;
                a3 = v8 * 280.0;
                rdPuppet_AdvanceTrack(pThing->rdthing.puppet, v6, a3);
            }
        }
    }
}

// Added
int sithPuppet_FindHitLoc(sithThing* pReceiverThing, rdVector3* pPos)
{
	if (pReceiverThing->rdthing.model3 && pReceiverThing->animclass)
	{
		if (pReceiverThing->rdthing.frameTrue != rdroid_frameTrue)
			rdPuppet_BuildJointMatrices(&pReceiverThing->rdthing, &pReceiverThing->lookOrientation);
		
		// find the closest joint to this position
		//rdHierarchyNode* pFoundNode = NULL;
		int foundJoint = -1;
		flex_t dist = 10000.0f;

		for (int jointIdx = 0; jointIdx < ARRAY_SIZE(pReceiverThing->animclass->bodypart_to_joint); ++jointIdx)
		{
			int nodeIdx = pReceiverThing->animclass->bodypart_to_joint[jointIdx];
			if(nodeIdx < 0 || nodeIdx >= pReceiverThing->rdthing.model3->numHierarchyNodes)
				continue;
		
			rdHierarchyNode* pNode = &pReceiverThing->rdthing.model3->hierarchyNodes[nodeIdx];
			int meshIdx = pNode->meshIdx;
			if (meshIdx == 0xffffffff)
				continue;
		
			rdModel3* pModel = pReceiverThing->rdthing.model3;
			int geoset = pReceiverThing->rdthing.geosetSelect;
			if (geoset == 0xffffffff)
				geoset = pModel->geosetSelect;
		
			rdMatrix34* meshMatrix = &pReceiverThing->rdthing.hierarchyNodeMatrices[pNode->idx];
		
			//flex_t radius = pModel->geosets[geoset].meshes[pNode->meshIdx].radius;
			flex_t distToCenter = rdVector_Dist3(pPos, &meshMatrix->scale);
			if (distToCenter < dist)
			{
				dist = distToCenter;
				foundJoint = jointIdx;
				//pFoundNode = pNode;
			}
		}
		
		//if(pFoundNode)
		//	std_pHS->messagePrint("hit node %s\n", pFoundNode->name);
		
		return foundJoint;
	}
	return -1;
}

#ifdef ANIMCLASS_NAMES

void sithPuppet_DebugDrawJointNames(sithThing* pThing)
{
	if (pThing->rdthing.type != RD_THINGTYPE_MODEL || !pThing->animclass || !pThing->puppet)
		return;

	// ignore player in POV view
	if ((sithCamera_currentCamera->cameraPerspective & 0xFC) == 0 && pThing == sithCamera_currentCamera->primaryFocus)
		return;

	for (int jointIdx = 0; jointIdx < ARRAY_SIZE(pThing->animclass->bodypart_to_joint); ++jointIdx)
	{
		int nodeIdx = pThing->animclass->bodypart_to_joint[jointIdx];
		if (nodeIdx < 0)
			continue;

		rdVector3 pos = pThing->rdthing.hierarchyNodeMatrices[nodeIdx].scale;

		rdVector3 jointPivotOffset;
		rdMatrix_TransformVector34(&jointPivotOffset, &pThing->rdthing.model3->hierarchyNodes[nodeIdx].pivot, &pThing->rdthing.hierarchyNodeMatrices[nodeIdx]);
		rdVector_Add3Acc(&pos, &jointPivotOffset);

		rdVector3 viewPos;
		rdMatrix_TransformPoint34(&viewPos, &pos, &rdCamera_pCurCamera->view_matrix);

		int clipResult = rdClip_SphereInFrustum(rdCamera_pCurCamera->pClipFrustum, &viewPos, 0.05f);
		if (clipResult == 2)
			continue;

		rdVector3 projPos;
		rdCamera_pCurCamera->fnProject(&projPos, &viewPos);

		const char* jointName = sithPuppet_jointNames[jointIdx];
	#ifdef TILE_SW_RASTER
		// tiletodo
	#else
		stdFont_DrawAsciiGPU(jkHud_pMsgFontSft, projPos.x, projPos.y, 999, jointName, 1, jkPlayer_hudScale);
	#endif
	}
}
#endif
