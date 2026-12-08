#include "rdPuppet.h"

#include <math.h>

#include "General/stdMath.h"
#include "Engine/rdroid.h"
#include "Engine/rdThing.h"
#include "Primitives/rdQuat.h"
#include "stdPlatform.h"
#include "jk.h"

#ifdef PUPPET_PHYSICS
rdPuppet_PostBuildFn_t rdPuppet_pPostBuildFn = NULL;
#endif

// Un-inlined: Clear track node flags with bounds check (added in Grim Fandango).
static void rdPuppet_ClearTrackNodes(rdPuppet* puppet, int trackNum)
{
	if (puppet->rdthing->model3->numHierarchyNodes < 0x40)
		_memset(puppet->tracks[trackNum].nodes, 0, sizeof(uint32_t) * puppet->rdthing->model3->numHierarchyNodes);
	else
		_memset(puppet->tracks[trackNum].nodes, 0, sizeof(puppet->tracks[trackNum].nodes));
}

#ifdef ANIM_BLEND_V2
int rdPuppet_SetTrackKeyframe(rdPuppet* pPuppet, int trackNum, rdKeyframe* pKeyframe, int lowPri, int highPri)
{
    if (trackNum < RDPUPPET_NUM_TRACKS || trackNum >= RDPUPPET_MAX_TRACKS)
        return 0;

    rdPuppetTrack* pTrack = &pPuppet->tracks[trackNum];
    if (pTrack->keyframe == pKeyframe)
        return 1;

    if (!pKeyframe)
    {
        pTrack->status = 0;
        pTrack->keyframe = NULL;
        pTrack->callback = NULL;
        return 1;
    }

    pTrack->speed = pKeyframe->fps;
    pTrack->keyframe = pKeyframe;
    pTrack->highPri = highPri;
    pTrack->lowPri = lowPri;
    pTrack->playSpeed = 0.0f;
    pTrack->curFrame = 0.0f;
    pTrack->prevFrame = 0.0f;
    pTrack->callback = NULL;
    pTrack->status = RDPUPPET_TRACK_IN_USE | RDPUPPET_TRACK_PLAYING;
    rdPuppet_ClearTrackNodes(pPuppet, trackNum);
    return 1;
}

void rdPuppet_SetTrackWeight(rdPuppet* pPuppet, int trackNum, flex_t weight)
{
    if (trackNum < 0 || trackNum >= RDPUPPET_MAX_TRACKS)
        return;

    rdPuppetTrack* pTrack = &pPuppet->tracks[trackNum];
    pTrack->status &= ~(RDPUPPET_TRACK_FADEIN | RDPUPPET_TRACK_FADEOUT);
    pTrack->playSpeed = weight;
}

void rdPuppet_ReleaseTrack(rdPuppet* pPuppet, int trackNum, flex_t fadeTime)
{
	if (trackNum < 0 || trackNum >= RDPUPPET_MAX_TRACKS)
		return;

	rdPuppetTrack* pTrack = &pPuppet->tracks[trackNum];
	if (!pTrack->keyframe)
		return;

	if (pTrack->callback)
		pTrack->callback(pPuppet->rdthing->parentSithThing, trackNum, 0);
	pTrack->callback = NULL;

	pTrack->status &= ~RDPUPPET_TRACK_FADEOUT_KEEP;

	// already invisible, just drop it
	if (pTrack->playSpeed <= 0.0f)
{
		pTrack->status = 0;
		pTrack->keyframe = NULL;
		return;
	}

	rdPuppet_FadeOutTrack(pPuppet, trackNum, fadeTime);
}

static uint32_t rdPuppet_FindLastAnimEntry(const rdJoint* pJoint, flex_t frame)
{
	uint32_t lastIdx = pJoint->numAnimEntries - 1;

	for (uint32_t i = 0; i < lastIdx; i++)
	{
		flex_t nextFrame = pJoint->paAnimEntries[i + 1].frameNum;
		if (nextFrame > frame)
			return i;
	}

	return lastIdx;
}

static void rdPuppet_EvaluateAnimEntry(rdAnimEntry* pEntry, flex_t frame, rdVector3* pOutPos, rdQuat* pOutRot)
{
	flex_t dt = frame - pEntry->frameNum;

	rdVector_Copy3(pOutPos, &pEntry->pos);
	if (pEntry->flags & 1)
		rdVector_MultAcc3(pOutPos, &pEntry->vel, dt);

	rdVector3 angles;
	rdVector_Copy3(&angles, &pEntry->orientation);
	if (pEntry->flags & 2)
		rdVector_MultAcc3(&angles, &pEntry->angVel, dt);

	rdVector_NormalizeAngleAcute3(&angles);

	rdMatrix34 tmp;
	rdMatrix_Build34(&tmp, &angles, pOutPos);
	rdQuat_BuildFrom34(pOutRot, &tmp);
}

static rdJoint* rdPuppet_GetKeyframeJoint(rdKeyframe* pKeyframe, rdHierarchyNode* pNode)
{
	if (!pKeyframe || !pKeyframe->paJoints || pNode->idx >= pKeyframe->numJoints2)
		return NULL;

	rdJoint* pJoint = &pKeyframe->paJoints[pNode->idx];
	if (!pJoint->numAnimEntries || !pJoint->paAnimEntries)
		return NULL;

	return pJoint;
	}

static int rdPuppet_SampleTrackNode(rdPuppetTrack* pTrack, rdHierarchyNode* pNode, rdVector3* pOutPos, rdQuat* pOutRot)
{
	if (!(pTrack->status & RDPUPPET_TRACK_PLAYING))
		return 0;

	rdJoint* pJoint = rdPuppet_GetKeyframeJoint(pTrack->keyframe, pNode);
	if (!pJoint)
		return 0;

	uint32_t entryIdx = pTrack->nodes[pNode->idx];
	if (entryIdx >= pJoint->numAnimEntries)
		entryIdx = pJoint->numAnimEntries - 1;

	rdPuppet_EvaluateAnimEntry(&pJoint->paAnimEntries[entryIdx], pTrack->curFrame, pOutPos, pOutRot);

	return 1;
	}

int rdPuppet_SampleKeyframeNode(rdKeyframe* pKeyframe, rdHierarchyNode* pNode, flex_t frame, rdVector3* pOutPos, rdQuat* pOutRot)
{
	rdJoint* pJoint = rdPuppet_GetKeyframeJoint(pKeyframe, pNode);
	if (!pJoint)
		return 0;

	uint32_t entryIdx = rdPuppet_FindLastAnimEntry(pJoint, frame);
	rdPuppet_EvaluateAnimEntry(&pJoint->paAnimEntries[entryIdx], frame, pOutPos, pOutRot);

	return 1;
}

static void rdPuppet_BuildNodeMatrixV2(rdThing* thing, rdPuppet* puppet, int nodeIdx)
{
	rdHierarchyNode* pNode = &thing->model3->hierarchyNodes[nodeIdx];

	rdPuppetBlendLayer samples[RDPUPPET_MAX_TRACKS];
	int numSamples = 0;

	for (int trackIdx = 0; trackIdx < RDPUPPET_MAX_TRACKS; trackIdx++)
	{
		rdPuppetTrack* pTrack = &puppet->tracks[trackIdx];
		if (!pTrack->keyframe)
			continue;

		if (pTrack->playSpeed < 0.0f)
			pTrack->playSpeed = 0.0f;

		flex_t weight = stdMath_SmoothStep(0.0f, 1.0f, pTrack->playSpeed); // smooth ease
		if (weight <= 0.0f)
			continue;

		rdPuppetBlendLayer sample;
		if (!rdPuppet_SampleTrackNode(pTrack, pNode, &sample.pos, &sample.rot))
			continue;

		sample.priority = (pTrack->keyframe->type & pNode->type) ? pTrack->highPri : pTrack->lowPri;
		sample.weight = weight;

		// insertion sort by priority (higher priority first)
		int sampleIdx = numSamples++;
		while (sampleIdx > 0 && samples[sampleIdx - 1].priority < sample.priority)
		{
			samples[sampleIdx] = samples[sampleIdx - 1];
			sampleIdx--;
		}
		samples[sampleIdx] = sample;
	}

	// each priority group fills what the higher groups left, the rest pose fills the rest
	rdVector3 finalPos;
	rdVector_Zero3(&finalPos);
	
	rdQuat finalRot;
	rdQuat_Set(&finalRot, 0.0f, 0.0f, 0.0f, 0.0f);

	flex_t remaining = 1.0f;
	for (int sampleIdx = 0; sampleIdx < numSamples && remaining > 0.0f;)
	{
		int priority = samples[sampleIdx].priority;

		rdPuppetBlendLayer group;
		group.weight = 0.0f;
		rdVector_Zero3(&group.pos);
		rdQuat_Set(&group.rot, 0.0f, 0.0f, 0.0f, 0.0f);

		for (; sampleIdx < numSamples && samples[sampleIdx].priority == priority; sampleIdx++)
		{
			rdVector_MultAcc3(&group.pos, &samples[sampleIdx].pos, samples[sampleIdx].weight);
			rdQuat_BlendAcc(&group.rot, &samples[sampleIdx].rot, samples[sampleIdx].weight);
			group.weight += samples[sampleIdx].weight;
	}

		// normalize to weight 1.0
		flex_t scale = remaining;
		if (group.weight > 1.0f)
	{
			scale /= group.weight;
			group.weight = 1.0f;
	}

		rdVector_MultAcc3(&finalPos, &group.pos, scale);
		rdQuat_BlendAcc(&finalRot, &group.rot, scale);
		remaining *= 1.0f - group.weight;
	}

	// fill in the rest (no pun intended) with the rest pose
	if (remaining > 0.0f)
	{
		rdQuat restRot;
		rdQuat_BuildFrom34(&restRot, &pNode->posRotMatrix);
		rdVector_MultAcc3(&finalPos, &pNode->pos, remaining);
		rdQuat_BlendAcc(&finalRot, &restRot, remaining);
	}

	rdQuat_NormalizeAcc(&finalRot);

	rdQuat_ToMatrixPos(&thing->hierarchyNodeMatrices[nodeIdx], &finalRot, &finalPos);

#ifdef PUPPET_PHYSICS
	rdVector3 finalAngles;
	rdMatrix_ExtractAngles34(&thing->hierarchyNodeMatrices[nodeIdx], &finalAngles);
	rdVector_Neg3(&thing->paHierarchyNodeVelocities[nodeIdx], &finalPos);
	rdVector_Neg3(&thing->paHierarchyNodeAngularVelocities[nodeIdx], &finalAngles);
#endif

	if (!rdVector_IsZero3(&thing->hierarchyNodes2[nodeIdx]))
		rdMatrix_PreRotate34(&thing->hierarchyNodeMatrices[nodeIdx], &thing->hierarchyNodes2[nodeIdx]);
}
#endif

rdPuppet* rdPuppet_New(rdThing *thing)
{
    rdPuppet* puppet = (rdPuppet *)rdroid_pHS->alloc(sizeof(rdPuppet));

    if (!puppet )
        return NULL;

    // Added: Moved this memset after the nullptr check
    _memset(puppet, 0, sizeof(rdPuppet));

    puppet->paused = 0;
    puppet->rdthing = thing;

    for (int i = 0; i < RDPUPPET_MAX_TRACKS; i++)
    {
        puppet->tracks[i].curFrame = 0.0;
        puppet->tracks[i].prevFrame = 0.0;
        if ( puppet->tracks[i].callback )
        {
            puppet->tracks[i].callback(puppet->rdthing->parentSithThing, i, 0);
        }
        puppet->tracks[i].field_4 = 0;
        puppet->tracks[i].keyframe = NULL;
        puppet->tracks[i].callback = NULL;
    }
    thing->puppet = puppet;
    return puppet;
}

void rdPuppet_Free(rdPuppet *puppet)
{
    // Moved: no nullptr deref
    if (!puppet) return;

    // Added: prevent UAFs
    for (int i = 0; i < RDPUPPET_MAX_TRACKS; i++)
    {
        puppet->tracks[i].field_4 = 0;
        puppet->tracks[i].keyframe = NULL;
        puppet->tracks[i].callback = NULL;
    }
    
    rdroid_pHS->free(puppet);
}

void rdPuppet_FreeEntry()
{
}

void rdPuppet_SetPause(rdPuppet *puppet, int paused)
{
    puppet->paused = paused;
}

void rdPuppet_SetTrackNoise(rdPuppet *puppet, int trackNum, flex_t noise)
{
    if ( noise != 0.0f )
    {
        puppet->tracks[trackNum].status |= RDPUPPET_TRACK_NOISE;
    }
    else
    {
        puppet->tracks[trackNum].status &= ~RDPUPPET_TRACK_NOISE;
    }
    puppet->tracks[trackNum].curFrame = noise;
}

void rdPuppet_SetTrackPriority(rdPuppet *puppet, int trackNum, int lowPri, int highPri)
{
    puppet->tracks[trackNum].lowPri = lowPri;
    puppet->tracks[trackNum].highPri = highPri;
}

// MOTS altered
void rdPuppet_BuildJointMatrices(rdThing *thing, rdMatrix34 *matrix)
{
    rdPuppet *puppet; // eax
    rdPuppetTrack *v4; // ebx
    rdJoint *v8; // esi
    int v9; // edi
    uint32_t v10; // eax
    intptr_t v12; // ecx
    rdAnimEntry *v13;
    rdKeyframe *v17; // ebp
    int v18; // ebx
    unsigned int v19; // ecx
    rdJoint *v20; // edx
    uint32_t v21; // eax
    flex_d_t v23; // st7
    rdAnimEntry *v24; // eax
    int v25; // ecx
    flex_d_t v29; // st6
    flex_d_t v30; // st7
    flex_d_t v33; // st7
    flex_d_t v35; // rtt
    flex_d_t v36; // st4
    flex_t v42; // edx
    flex_d_t v45; // st7
    flex_d_t v46; // st7
    flex_d_t v48; // st5
    flex_d_t v50; // st7
    rdVector3 *v61; // ecx
    flex_t v70; // [esp+14h] [ebp-70h]
    flex_t v71; // [esp+18h] [ebp-6Ch]
    int v73; // [esp+1Ch] [ebp-68h]
    int v75; // [esp+20h] [ebp-64h]
    int v77; // [esp+24h] [ebp-60h]
    rdModel3 *model; // [esp+28h] [ebp-5Ch]
    int v80; // [esp+30h] [ebp-54h]
    int v82; // [esp+34h] [ebp-50h]
    rdVector3 a3; // [esp+3Ch] [ebp-48h] BYREF
    rdVector3 a4; // [esp+48h] [ebp-3Ch] BYREF
    flex_t v86; // [esp+54h] [ebp-30h]
    flex_t v87; // [esp+58h] [ebp-2Ch]
    flex_t v88; // [esp+5Ch] [ebp-28h]
    rdVector3 v89; // [esp+60h] [ebp-24h]
    rdVector3 v90; // [esp+6Ch] [ebp-18h]
    rdVector3 v91; // [esp+78h] [ebp-Ch]
    rdVector3 tmp1;

    model = thing->model3;
    puppet = thing->puppet;
    if ( thing->field_18 )
    {
        return;
    }

    // Added: Fix a crash?
    if (!thing->hierarchyNodeMatrices) return;

    if ( !puppet || puppet->paused )
    {
        for (int i = 0; i < model->numHierarchyNodes; i++)
        {
            rdMatrix_Copy34(&thing->hierarchyNodeMatrices[i], &model->hierarchyNodes[i].posRotMatrix);
        }
        goto accumulate_finalize;
    }
    
    for (int i = 0; i < RDPUPPET_MAX_TRACKS; i++)
    {
        v4 = &puppet->tracks[i];

        //if (thing->parentSithThing == sithPlayer_pLocalPlayerThing && v4->keyframe)
        //    stdPlatform_Printf("%d %s (%x/%u) %p %x %f\n", i, v4->keyframe->name, v4->keyframe->id, v4->keyframe->id, v4->keyframe, v4->status, v4->playSpeed);

        // Added: paJoints check
        if (!(v4->status && v4->keyframe && v4->keyframe->paJoints)) {
            continue;
        }
        
        for (int j = 0; j < v4->keyframe->numJoints2; j++)
        {
            v8 = &v4->keyframe->paJoints[j];
            v9 = 0;
            if (!v8->numAnimEntries) continue;

            // Added: this spot keeps crashing, add bounds checks
            if (v8->nodeIdx < 0 || v8->nodeIdx >= RDPUPPET_MAX_NODES)
            {
                v8->nodeIdx = 0;
            }

            v10 = v4->nodes[v8->nodeIdx];// nodeIdx

            // Added: keep ASAN happy and prevent OOB accesses
            if (v10 >= v8->numAnimEntries) {
                v10 = v8->numAnimEntries - 1;
            }

            if ( v10 == v8->numAnimEntries - 1 ) {
                continue;
            }
            
            v12 = v10 + 1;

            // TODO: TODOA had an OOB access here
            if ( v4->curFrame < (flex_d_t)v8->paAnimEntries[v10 + 1].frameNum ) {
                continue;
            }
            
            v13 = &v8->paAnimEntries[v10 + 2];
            do
            {
                if ( v12 == v8->numAnimEntries - 1 )
                {
                    v9 = 1;
                }
                else if ( v4->curFrame >= (flex_d_t)v13->frameNum )
                {
                    ++v12;
                    ++v13;
                }
                else
                {
                    v9 = 1;
                }
            }
			
            while ( !v9 );
            v4->nodes[j] = v12;
        }
    }

#ifdef ANIM_BLEND_V2
	extern int jkPlayer_smoothAnims;
	if (jkPlayer_smoothAnims)
	{
		for (int i = 0; i < model->numHierarchyNodes; i++)
		{
			rdPuppet_BuildNodeMatrixV2(thing, puppet, i);
		}
		goto accumulate_finalize;
	}
#endif

    for (v80 = 0; v80 < model->numHierarchyNodes; v80++)
    {
	#ifdef PUPPET_PHYSICS
		rdVector_Zero3(&thing->paHierarchyNodeVelocities[v80]);
		rdVector_Zero3(&thing->paHierarchyNodeAngularVelocities[v80]);
	#endif
        rdHierarchyNode* nodeIter = &model->hierarchyNodes[v80];
        v75 = 0;
        v73 = 0;
        v70 = 0.0;
        v71 = 0.0;
        rdVector_Zero3(&a4);
        rdVector_Zero3(&a3);
        rdVector_Zero3(&v90);
        rdVector_Zero3(&v91);
        for (int j = 0; j < RDPUPPET_MAX_TRACKS; j++)
        {
            rdPuppetTrack* trackIter = &puppet->tracks[j];
            v17 = trackIter->keyframe;
            if (!v17) {
                continue;
            }
            // Added: lowmem nullptr checks
            if (!v17->paJoints) {
                continue;
            }
            
            v18 = (v17->type & nodeIter->type) ? trackIter->highPri : trackIter->lowPri;
            if (!(trackIter->status & RDPUPPET_TRACK_PLAYING)) {
                continue;
            }
            
            v19 = nodeIter->idx;
            v20 = &v17->paJoints[v19]; // overflow in orig? added (moved): v19 < v17->numJoints2, added v20->paAnimEntries nullptr check
            if (!(v19 < v17->numJoints2 && v20->numAnimEntries && v20->paAnimEntries)) {
                continue;
            }
            
            if ( v18 >= v73 && (v18 >= v75 || v70 < 1.0) && v19 < v17->numJoints2 )
            {
                v21 = trackIter->nodes[v19];

                // Added: prevent overflow
                if (v21 >= v20->numAnimEntries) {
                    v21 = v20->numAnimEntries-1;
                }
                if (v21 < 0) {
                    v21 = 0;
                }

                v23 = trackIter->curFrame - v20->paAnimEntries[v21].frameNum;
                v24 = &v20->paAnimEntries[v21];
                v25 = v24->flags;
                if (v25 & 1)
                {
                    rdVector_Copy3(&v89, &v24->pos);
                    rdVector_MultAcc3(&v89, &v24->vel, v23);
                }
                else
                {
                    rdVector_Copy3(&v89, &v24->pos);
                }
                if (v25 & 2)
                {
                    rdVector_Copy3(&tmp1, &v24->orientation);
                    rdVector_MultAcc3(&tmp1, &v24->angVel, v23);
                }
                else
                {
                    rdVector_Copy3(&tmp1, &v24->orientation);
                }
                rdVector_Sub3Acc(&v89, &nodeIter->pos);
                rdVector_Sub3Acc(&tmp1, &nodeIter->rot);
                rdVector_NormalizeAngleAcute3(&tmp1);
                if (trackIter->playSpeed <= 1.0)
                {
                    // Added: Make sure anims don't leak in blending
                    if (trackIter->playSpeed < 0.0)
                        trackIter->playSpeed = 0.0;

                    rdVector_Scale3Acc(&v89, trackIter->playSpeed);
                    rdVector_Scale3Acc(&tmp1, trackIter->playSpeed);
                }
                if (v18 == v75)
                {
                    rdVector_Add3Acc(&a4, &v89);
                    rdVector_Add3Acc(&a3, &tmp1);
                    v70 += trackIter->playSpeed;
                }
                else if (v18 <= v75)
                {
                    if (v18 <= v73)
                    {
                        rdVector_Add3Acc(&v90, &v89);
                        rdVector_Add3Acc(&v91, &tmp1);
                        v71 += trackIter->playSpeed;
                    }
                    else
                    {
                        v90 = v89;
                        rdVector_Copy3(&v91, &tmp1);
                        v71 = trackIter->playSpeed;
                        v73 = v18;
                    }
                }
                else
                {
                    v90 = a4;
                    v91 = a3;
                    v71 = v70;
                    v73 = v75;
                    a4 = v89;
                    v75 = v18;
                    rdVector_Copy3(&a3, &tmp1);
                    v70 = trackIter->playSpeed;
                }
            }
        }


        if (v70 >= 1.0 || v71 <= 0.0)
        {
            if (v70 > 1.0) {
                v50 = 1.0 / v70;
                rdVector_Scale3Acc(&a4, v50);
                rdVector_Scale3Acc(&a3, v50);
            }
        }
        else
        {
            if (v71 > 1.0) {
                v45 = 1.0 / v71;
                rdVector_Scale3Acc(&v90, v45);
                rdVector_Scale3Acc(&v91, v45);
            }
            v46 = 1.0 - v70;
            rdVector_MultAcc3(&a4, &v90, v46);
            rdVector_MultAcc3(&a3, &v91, v46);
        }

        rdVector_NormalizeAngleAcute3(&a3);
        rdVector_Add3Acc(&a4, &nodeIter->pos);
        rdVector_Add3Acc(&a3, &nodeIter->rot);

#ifdef PUPPET_PHYSICS
			rdVector_Neg3(&thing->paHierarchyNodeVelocities[v80], &a4);
			rdVector_Neg3(&thing->paHierarchyNodeAngularVelocities[v80], &a3);
#endif

        rdMatrix_Build34(&thing->hierarchyNodeMatrices[v80], &a3, &a4);
        v61 = &thing->hierarchyNodes2[v80];
        if ( !rdVector_IsZero3(v61) )
            rdMatrix_PreRotate34(&thing->hierarchyNodeMatrices[v80], &thing->hierarchyNodes2[v80]);
    }

accumulate_finalize:
	// added
	//if(thing->rootJoint != 0)
	//	rdMatrix_Identity34(&thing->hierarchyNodeMatrices[thing->rootJoint]);
	rdThing_AccumulateMatrices(thing, &model->hierarchyNodes[/*thing->rootJoint*/0], matrix); // Added: rootJoint
   
#ifdef PUPPET_PHYSICS
	// post-process world matrices (foot/look IK)
	if (rdPuppet_pPostBuildFn && puppet && !puppet->paused)
		rdPuppet_pPostBuildFn(thing);
#endif
   
    thing->frameTrue = rdroid_frameTrue;
}

int rdPuppet_ResetTrack(rdPuppet *puppet, int trackNum)
{
    if ( puppet->tracks[trackNum].callback )
        puppet->tracks[trackNum].callback(puppet->rdthing->parentSithThing, trackNum, 0);
    puppet->tracks[trackNum].status = 0;
    puppet->tracks[trackNum].keyframe = 0;
    puppet->tracks[trackNum].callback = 0;
    return 1;
}

// MOTS altered
int rdPuppet_UpdateTracks(rdPuppet *puppet, flex_t deltaSeconds)
{
    //return _rdPuppet_UpdateTracks(puppet, deltaSeconds);
    
    rdPuppetTrack *v3; // esi
    int v13; // [esp+14h] [ebp-4h]

    v13 = 0;
    if (puppet->paused)
        return 0;

    for (uint32_t v2 = 0; v2 < RDPUPPET_MAX_TRACKS; v2++)
    {
        rdPuppetTrack* track = &puppet->tracks[v2];
        if (!track->status)
            continue;

        ++v13;
		if (track->status & RDPUPPET_TRACK_MOTS_SKIP) continue; // MOTS added

		if ( (track->status & RDPUPPET_TRACK_PAUSED) == 0 )
        {
            rdPuppet_AdvanceTrack(puppet, v2, track->speed * deltaSeconds);
        }

        if (track->status & RDPUPPET_TRACK_FADEIN)
        {
            track->playSpeed += track->fadeSpeed * deltaSeconds;
            if ( track->playSpeed >= 1.0 ) // verified
            {
                track->playSpeed = 1.0;
                track->status &= ~RDPUPPET_TRACK_FADEIN;
            }
        }
        else if (track->status & RDPUPPET_TRACK_FADEOUT)
        {
            track->playSpeed -= track->fadeSpeed * deltaSeconds;
            
            //if (puppet->rdthing->parentSithThing == sithPlayer_pLocalPlayerThing)
            //    stdPlatform_Printf("%u %f %f %f %f %u\n", v2, track->playSpeed, track->fadeSpeed, deltaSeconds, track->prevFrame, track->keyframe->numFrames);
            
            if ( track->playSpeed <= 0.0 ) // verified
            {
                if ( (track->status & RDPUPPET_TRACK_FADEOUT_KEEP) != 0 )
                {
                    track->status &= ~RDPUPPET_TRACK_FADEOUT;
                    track->status |= RDPUPPET_TRACK_PAUSED;
                }
                else
                {
                    if ( track->callback )
                        track->callback(puppet->rdthing->parentSithThing, v2, 0);
                    track->status = 0;
                    track->keyframe = 0;
                    track->callback = 0;
                }
            }
        }
    }

    return v13;
}

int rdPuppet_AddTrack(rdPuppet *puppet, rdKeyframe *keyframe, int lowPri, int highPri)
{
    rdPuppetTrack *v4; // ecx
    int newTrackIdx; // esi
    rdPuppetTrack *v6; // eax
    int result; // eax
    rdPuppetTrack *newTrack; // edx

    v4 = puppet->tracks;
	for (newTrackIdx = 0; newTrackIdx < RDPUPPET_NUM_TRACKS; newTrackIdx++)
    {
        if ( !puppet->tracks[newTrackIdx].status )
            break;
    }

	if ( newTrackIdx >= RDPUPPET_NUM_TRACKS )
    {
#ifdef ANIM_BLEND_V2
		// take the one with the lowest contribution
		int bestIdx = -1;
		flex_t bestWeight = 2.0f;
		for (int i = 0; i < RDPUPPET_NUM_TRACKS; i++)
		{
			rdPuppetTrack* pTrack = &puppet->tracks[i];
			if (!(pTrack->status & RDPUPPET_TRACK_FADEOUT) || (pTrack->status & (RDPUPPET_TRACK_HOLD_AT_END | RDPUPPET_TRACK_FADEOUT_KEEP)))
				continue;

			if (pTrack->playSpeed < bestWeight)
			{
				bestWeight = pTrack->playSpeed;
				bestIdx = i;
			}
		}

		if (bestIdx < 0)
			return -1;

		newTrackIdx = bestIdx;
#else
        newTrackIdx = 0;
        while ( (v4->status & RDPUPPET_TRACK_FADEOUT) == 0 || (v4->status & (RDPUPPET_TRACK_HOLD_AT_END | RDPUPPET_TRACK_FADEOUT_KEEP)) != 0 )
        {
            ++newTrackIdx;
            ++v4;
            if ( newTrackIdx >= RDPUPPET_NUM_TRACKS )
                return -1;
        }
#endif

        if ( puppet->tracks[newTrackIdx].callback )
            puppet->tracks[newTrackIdx].callback(puppet->rdthing->parentSithThing, newTrackIdx, 0);

        puppet->tracks[newTrackIdx].status = 0;
        puppet->tracks[newTrackIdx].keyframe = 0;
        puppet->tracks[newTrackIdx].callback = 0;

		if ( newTrackIdx >= RDPUPPET_NUM_TRACKS )
            return -1;
    }
    
    newTrack = &puppet->tracks[newTrackIdx];
    newTrack->speed = keyframe->fps;
    newTrack->keyframe = keyframe;
    newTrack->highPri = highPri;
    newTrack->lowPri = lowPri;
    newTrack->status |= RDPUPPET_TRACK_IN_USE;
    newTrack->playSpeed = 0.0;
    
    rdPuppet_ClearTrackNodes(puppet, newTrackIdx);
    result = newTrackIdx;
    newTrack->curFrame = 0.0;
    newTrack->prevFrame = 0.0;
    newTrack->status = RDPUPPET_TRACK_IN_USE | RDPUPPET_TRACK_PLAYING;
    return result;
}

void rdPuppet_SetCallback(rdPuppet *a1, int trackNum, rdPuppetTrackCallback_t callback)
{
    a1->tracks[trackNum].callback = callback;
}

int rdPuppet_FadeInTrack(rdPuppet *puppet, int trackNum, flex_t speed)
{
    puppet->tracks[trackNum].status = puppet->tracks[trackNum].status & ~RDPUPPET_TRACK_FADEOUT | (RDPUPPET_TRACK_PLAYING | RDPUPPET_TRACK_FADEIN);
    if ( speed <= 0.0 )
    {
        puppet->tracks[trackNum].fadeSpeed = 1.0;
        return 1;
    }
    else
    {
        puppet->tracks[trackNum].fadeSpeed = 1.0 / speed;
        return 1;
    }
}

void rdPuppet_AdvanceTrack(rdPuppet *puppet, int trackNum, flex_t a3)
{
    //_rdPuppet_AdvanceTrack(puppet, trackNum, a3);
    //return;
    
    rdKeyframe *v4; // ecx
    rdPuppetTrack *v5; // esi
    flex_d_t v6; // st7
    //unsigned int v11; // ebx
    rdKeyframe *v12; // ecx
    int v20; // [esp+14h] [ebp-8h]
    flex_t v21; // [esp+18h] [ebp-4h]
    flex_t v22; // [esp+2Ch] [ebp+10h]

    v21 = 0.0;
    v20 = 0;
    v4 = puppet->tracks[trackNum].keyframe;
    v5 = &puppet->tracks[trackNum];
    if ( !v4 || a3 == 0.0 )
        return;

	v22 = a3 + puppet->tracks[trackNum].prevFrame;
    v6 = (flex_d_t)v4->numFrames;
    puppet->tracks[trackNum].curFrame = v22;

    if ( v22 >= v6 )
    {
        if (v5->status & RDPUPPET_TRACK_REMOVE_AT_END)
        {
            puppet->tracks[trackNum].curFrame = v6;
            v20 = 1;
        }
        else if (v5->status & RDPUPPET_TRACK_HOLD_AT_END)
        {
            puppet->tracks[trackNum].curFrame = v6;
            v5->status |= RDPUPPET_TRACK_PAUSED;
        }
        else if ( v5->status & RDPUPPET_TRACK_FADE_AT_END )
        {
            puppet->tracks[trackNum].fadeSpeed = 4.0;
            puppet->tracks[trackNum].curFrame = v6;
            v5->status &= ~RDPUPPET_TRACK_FADEIN;
            v5->status |= RDPUPPET_TRACK_FADEOUT;
            v5->status |= RDPUPPET_TRACK_PAUSED;
        }
        else
        {
            v21 = stdMath_Floor(v22 / v6 + 0.5);
            size_t v11 = sizeof(uint32_t) * puppet->rdthing->model3->numHierarchyNodes;
            puppet->tracks[trackNum].curFrame -= (flex_d_t)puppet->tracks[trackNum].keyframe->numFrames * v21;
            
            rdPuppet_ClearTrackNodes(puppet, trackNum);
        }
        
    }
    if ( puppet->tracks[trackNum].callback )
    {
        if ( v4->numMarkers )
        {
            if ( v21 == 0.0 )
            {
                for (uint32_t v13 = 0; v13 < v4->numMarkers; v13++)
                {
                    if ( v4->markers.marker_float[v13] > (flex_d_t)puppet->tracks[trackNum].curFrame )
                        break;
                    if ( v4->markers.marker_float[v13] > (flex_d_t)puppet->tracks[trackNum].prevFrame || puppet->tracks[trackNum].prevFrame == 0.0 )
                    {
                        puppet->tracks[trackNum].callback(puppet->rdthing->parentSithThing, trackNum, v4->markers.marker_int[v13]);
                    }
                }
            }
            else if ( v21 <= 1.0 )
            {
                for (uint32_t v17 = 0; v17 < v4->numMarkers; v17++)
                {
                    if ( v4->markers.marker_float[v17] > (flex_d_t)puppet->tracks[trackNum].prevFrame
                      || v4->markers.marker_float[v17] <= (flex_d_t)puppet->tracks[trackNum].curFrame )
                    {
                        puppet->tracks[trackNum].callback(puppet->rdthing->parentSithThing, trackNum, v4->markers.marker_int[v17]);
                    }
                }
            }
            else
            {
                for (uint32_t v15 = 0; v15 < v4->numMarkers; v15++)
                {
                    puppet->tracks[trackNum].callback(puppet->rdthing->parentSithThing, trackNum, v4->markers.marker_int[v15]);
                }
            }
        }
    }

    if ( v20 )
    {
        if ( puppet->tracks[trackNum].callback )
            puppet->tracks[trackNum].callback(puppet->rdthing->parentSithThing, trackNum, 0);
        v5->status = 0;
        puppet->tracks[trackNum].keyframe = 0;
        puppet->tracks[trackNum].callback = 0;
    }
    else
    {
        puppet->tracks[trackNum].prevFrame = puppet->tracks[trackNum].curFrame;
    }
}

int rdPuppet_FadeOutTrack(rdPuppet *puppet, int trackNum, flex_t speed)
{
    puppet->tracks[trackNum].status = puppet->tracks[trackNum].status & ~RDPUPPET_TRACK_FADEIN | RDPUPPET_TRACK_FADEOUT;
    if ( speed <= 0.0 )
    {
        puppet->tracks[trackNum].fadeSpeed = 1.0;
        return 1;
    }
    else
    {
        puppet->tracks[trackNum].fadeSpeed = 1.0 / speed;
        return 1;
    }
}

void rdPuppet_SetTrackSpeed(rdPuppet *puppet, int trackNum, flex_t speed)
{
    puppet->tracks[trackNum].speed = speed;
}

int rdPuppet_SetStatus(rdPuppet *puppet, int trackNum, int status)
{
    puppet->tracks[trackNum].status |= status;
    return 1;
}

int rdPuppet_PlayTrack(rdPuppet *puppet, int trackNum)
{
    rdPuppetTrack *v2; // eax

    v2 = &puppet->tracks[trackNum];
    v2->status = v2->status & ~RDPUPPET_TRACK_PAUSED | RDPUPPET_TRACK_PLAYING;
    v2->playSpeed = 1.0;
    return 1;
}

void rdPuppet_unk(rdPuppet *puppet, int trackNum)
{
    rdPuppetTrack *v2; // edx

    v2 = &puppet->tracks[trackNum];

    rdPuppet_ClearTrackNodes(puppet, trackNum);

    v2->curFrame = 0.0;
    v2->prevFrame = 0.0;
    v2->status = RDPUPPET_TRACK_IN_USE | RDPUPPET_TRACK_PLAYING;
}

int rdPuppet_RemoveTrack(rdPuppet *puppet, rdThing *rdthing)
{
    puppet->paused = 0;
    puppet->rdthing = rdthing;
    for (int i = 0; i < RDPUPPET_MAX_TRACKS; i++)
    {
        puppet->tracks[i].curFrame = 0.0;
        puppet->tracks[i].prevFrame = 0.0;
        if ( puppet->tracks[i].callback )
        {
            puppet->tracks[i].callback(puppet->rdthing->parentSithThing, i, 0);
        }
        puppet->tracks[i].status = 0;
        puppet->tracks[i].keyframe = 0;
        puppet->tracks[i].callback = 0;
    }

    return 1;
}
