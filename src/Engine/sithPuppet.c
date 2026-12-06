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
#include <math.h>

#ifdef PUPPET_PHYSICS
#include "Modules/sith/Engine/sithRagdoll.h"

#define FOOTIK_MAX_OFFSET (0.12f) // roughly player height (not sure if insert offset or physics height are reliable for this)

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

	flex_t standHeight = sithPhysics_ThingGetInsertOffsetZ(pThing);
	flex_t maxDist = standHeight + FOOTIK_MAX_OFFSET + 0.05f;
	rdVector3 footNormal;
	flex_t hitDist = sithPuppet_TraceGround(pFootSector, pThing, &start, &down, maxDist, &footNormal);
	if (hitDist < 0.0f)
		return 0.0f;

	flex_t offset = standHeight - hitDist;

	// fail if we're on a steep ledge or cliff that's too high
	if (stdMath_Fabs(offset) > FOOTIK_MAX_OFFSET)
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

static void sithPuppet_FootIK(rdThing* pRdThing)
{
	if (!jkPlayer_smoothAnims)
		return;

	sithThing* pThing = pRdThing->parentSithThing;
	if (!pThing || &pThing->rdthing != pRdThing || !pThing->animclass || !pThing->sector)
		return;

	if (pThing->type != SITH_THING_ACTOR && pThing->type != SITH_THING_PLAYER)
		return;

	if ((pThing->thingflags & SITH_TF_DEAD) || !(pThing->attach_flags & SITH_ATTACH_WORLDSURFACE))
		return;

	// leg joints come from the ragdoll definition (otherwise I have to bring back all of the joint/pup file modifications)
	sithRagdoll* pRagdoll = pThing->animclass->ragdoll;
	if (!pRagdoll)
		return;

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
			int part = sithRagdoll_FindJointForBodypart(pRagdoll, legNames[i][k]);
			legs[i][k] = (part >= 0) ? pRagdoll->bodypart[part].nodeIdx : -1;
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
#endif

static const char* sithPuppet_animNames[43+2] = {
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
#ifdef REGIONAL_DAMAGE
	"hip",
	"rshoulder",
	"lshoulder",
	"rforearm",
	"lforearm",
	"rhand",
	"lhand",
	"rthigh",
	"lthigh",
	"rcalf",
	"lcalf",
	"rfoot",
	"lfoot",
#ifdef PUPPET_PHYSICS
	"btail",
	"mtail",
	"ttail",
	"bcloak",
	"mcloak",
	"tcloak",
	"bwing",
	"mwing",
	"twing",
	"fskirt",
	"bskirt",
	"lskirt",
	"rskirt",
	"tcape",
	"mcape",
	"bcape",
	"fbelt",
	"bbelt",
	"lbelt",
	"rbelt",
	"bponytail",
	"mponytail",
	"tponytail",
#endif
#else
	"free",
#endif
};
static_assert(sizeof(sithPuppet_jointNames) / sizeof(sithPuppet_jointNames[0]) == JOINTTYPE_NUM_JOINTS, "sithPuppet_jointNames out of sync with JOINTTYPE");
#endif

enum MARKERS
{
	MARKER_STOP                 = 0,
	MARKER_WALK_LEFT            = 1,
	MARKER_WALK_RIGHT           = 2,
	MARKER_AI_FIRE              = 3,
	MARKER_ENABLE_SABER_DAMAGE  = 4,
	MARKER_DISABLE_SABER_DAMAGE = 5,
	MARKER_SWIM_LEFT            = 6,
	MARKER_TREAD_WATER          = 7,
	MARKER_RUN_LEFT             = 8,
	MARKER_RUN_RIGHT            = 9,
	MARKER_CORPSE_HIT           = 10,
	MARKER_JUMP_LOW             = 11,
	MARKER_JUMP_HIGH            = 12,
	MARKER_SWIM_RIGHT           = 13,
	MARKER_RESET_SABER_DAMAGE   = 14,
	MARKER_AI_LEAP              = 15,
	MARKER_AI_CHARGE            = 16
};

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
        rdPuppet_pPostBuildFn = sithPuppet_FootIK;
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
    if ( (a5 & 8) != 0 )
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
    if ( (a5 & 2) != 0 )
    {
        rdPuppet_SetStatus(puppet, trackNum, 0x20);
    }
    else if ( (a5 & 0x20) != 0 )
    {
        rdPuppet_SetStatus(puppet, trackNum, 0x80);
    }
    else if ( (a5 & 4) != 0 )
    {
        rdPuppet_SetStatus(puppet, trackNum, 0x40);
    }
    if ( (a5 & 1) != 0 )
        rdPuppet_SetTrackSpeed(puppet, trackNum, 0.0);
    if ( (a5 & 0x10) != 0 )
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

    for ( trackNum = 0; trackNum < 4; ++trackNum )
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
			if ( v5 )
			{
				if ( (v5->flags & 1) != 0 )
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
            // hack so we don't ping-pong between standing and turning whem slowly turning
            if ( jkPlayer_smoothAnims && thing->puppet )
            {
                int curAnim = thing->puppet->currentAnimation;
                if ( curAnim == SITH_ANIM_TURNLEFT || curAnim == SITH_ANIM_TURNRIGHT )
                {
					// check if we're still turning in the same direction or if we just started turning and it hasn't been long enough to switch yet
                    int stillTurning = (curAnim == SITH_ANIM_TURNRIGHT) ? (thinga > 0.003) : (thinga < -0.003);
                    int justStarted = (sithTime_curMs - (uint32_t)thing->puppet->animStartedMs < 300);
                    if (stillTurning || justStarted)
                    {
						// keep the animation and jump ahead
                        anim = curAnim;
                        goto LABEL_51;
                    }
                }
            }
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
					rdPuppet_ReleaseTrack(rdPup, v5, 0.1f); // fade instead of pop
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
        if ( (v5->flags & 1) != 0 )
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
