#ifndef _RDQUAT_H
#define _RDQUAT_H

#include "types.h"

void rdQuat_Set(rdQuat* out, flex_t x, flex_t y, flex_t z, flex_t w);
void rdQuat_Identity(rdQuat* out);

void rdQuat_BuildFromAxisAngle(rdQuat* out, rdVector3* axis, flex_t angle);
void rdQuat_BuildFromAngles(rdQuat* out, rdVector3* angles);
void rdQuat_BuildFrom34(rdQuat* out, const rdMatrix34* matrix);
void rdQuat_BuildFromVectors(rdQuat* out, const rdVector3* v1, const rdVector3* v2);

void rdQuat_ExtractAxisAngle(rdQuat* q, rdVector3* axis, flex_t* angle);
void rdQuat_ExtractAngles(rdQuat* q, rdVector3* angles);

void rdQuat_Mul(rdQuat* out, rdQuat* qa, rdQuat* qb);
void rdQuat_MulAcc(rdQuat* qa, rdQuat* qb);

flex_t rdQuat_Dot(const rdQuat* qa, const rdQuat* qb);
flex_t rdQuat_LenSq(const rdQuat* q);

void rdQuat_TransformVector(rdVector3* out, const rdQuat* q, const rdVector3* v);

void rdQuat_Conjugate(rdQuat* out, const rdQuat* q);
void rdQuat_ConjugateAcc(rdQuat* q);

void rdQuat_ToMatrix(rdMatrix34* out, const rdQuat* q);
void rdQuat_ToMatrixPos(rdMatrix34* out, const rdQuat* q, const rdVector3* pos);

void rdQuat_Slerp(rdQuat* out, const rdQuat* qa, const rdQuat* qb, const flex_t c);
void rdQuat_Nlerp(rdQuat* out, const rdQuat* qa, const rdQuat* qb, const flex_t c);
void rdQuat_BlendAcc(rdQuat* acc, const rdQuat* q, flex_t weight);

flex_t rdQuat_NormalizeAcc(rdQuat* q);
void rdQuat_Inverse(rdQuat* out, const rdQuat* q);

int rdQuat_IsZero(const rdQuat* q);

#endif // _RDQUAT_H
