#include "rdQuat.h"

#include <math.h>
#include "rdMatrix.h"
#include "General/stdMath.h"
#include "Primitives/rdMath.h"

#define RDQUAT_EPSILON (0.000001f)

void rdQuat_Set(rdQuat* out, flex_t x, flex_t y, flex_t z, flex_t w)
{
	out->x = x;
	out->y = y;
	out->z = z;
	out->w = w;
}

void rdQuat_Identity(rdQuat* out)
{
	rdQuat_Set(out, 0.0f, 0.0f, 0.0f, 1.0f);
}

void rdQuat_BuildFromAxisAngle(rdQuat* out, rdVector3* axis, flex_t angle)
{
	flex_t s, c;
	stdMath_SinCos(angle * 0.5f, &s, &c);
	out->w = c;
	out->x = axis->x * s;
	out->y = axis->y * s;
	out->z = axis->z * s;
}

void rdQuat_BuildFromAngles(rdQuat* out, rdVector3* angles)
{
	rdMatrix34 tmp;
	rdMatrix_BuildRotate34(&tmp, angles);
	rdQuat_BuildFrom34(out, &tmp);
}

void rdQuat_BuildFrom34(rdQuat* out, const rdMatrix34* matrix)
{
	flex_t m00 = matrix->rvec.x, m01 = matrix->lvec.x, m02 = matrix->uvec.x;
	flex_t m10 = matrix->rvec.y, m11 = matrix->lvec.y, m12 = matrix->uvec.y;
	flex_t m20 = matrix->rvec.z, m21 = matrix->lvec.z, m22 = matrix->uvec.z;
	flex_t trace = m00 + m11 + m22;
	flex_t s;

	if (trace > 0.0f)
	{
		s = sqrtf(trace + 1.0f) * 2.0f;
		out->w = 0.25f * s;
		out->x = (m21 - m12) / s;
		out->y = (m02 - m20) / s;
		out->z = (m10 - m01) / s;
	}
	else if (m00 > m11 && m00 > m22)
	{
		s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
		out->w = (m21 - m12) / s;
		out->x = 0.25f * s;
		out->y = (m01 + m10) / s;
		out->z = (m02 + m20) / s;
	}
	else if (m11 > m22)
	{
		s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
		out->w = (m02 - m20) / s;
		out->x = (m01 + m10) / s;
		out->y = 0.25f * s;
		out->z = (m12 + m21) / s;
	}
	else
	{
		s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
		out->w = (m10 - m01) / s;
		out->x = (m02 + m20) / s;
		out->y = (m12 + m21) / s;
		out->z = 0.25f * s;
	}
	rdQuat_NormalizeAcc(out);
}

void rdQuat_BuildFromVectors(rdQuat* out, const rdVector3* from, const rdVector3* to)
{
	rdVector3 a, b, cross;
	rdVector_Normalize3(&a, from);
	rdVector_Normalize3(&b, to);

	flex_t dot = rdVector_Dot3(&a, &b);
	if (dot < -1.0f + RDQUAT_EPSILON)
	{
		// 180 degrees around any perpendicular axis
		rdVector_Cross3(&cross, &rdroid_xVector3, &a);
		if (rdVector_Len3(&cross) < RDQUAT_EPSILON)
			rdVector_Cross3(&cross, &rdroid_yVector3, &a);
		rdVector_Normalize3Acc(&cross);
		rdQuat_Set(out, cross.x, cross.y, cross.z, 0.0f);
		return;
	}

	rdVector_Cross3(&cross, &a, &b);
	rdQuat_Set(out, cross.x, cross.y, cross.z, 1.0f + dot);
	rdQuat_NormalizeAcc(out);
}


void rdQuat_ExtractAxisAngle(rdQuat* q, rdVector3* axis, float* angle)
{
	flex_t w = stdMath_Clamp(q->w, -1.0f, 1.0f);
	flex_t s = sqrtf(1.0f - w * w); // sin(angle / 2)

	*angle = 2.0f * (90.0f - stdMath_ArcSin3(w)); // 2 * acos(w), degrees
	if (s < RDQUAT_EPSILON)
	{
		rdVector_Copy3(axis, &rdroid_zVector3);
		*angle = 0.0f;
		return;
	}
	axis->x = q->x / s;
	axis->y = q->y / s;
	axis->z = q->z / s;
}

void rdQuat_ExtractAngles(rdQuat* q, rdVector3* angles)
{
	rdMatrix34 tmp;
	rdQuat_ToMatrix(&tmp, q);
	rdMatrix_ExtractAngles34(&tmp, angles);
}

void rdQuat_Mul(rdQuat* out, rdQuat* qa, rdQuat* qb)
{
	rdQuat r;
	r.w = qa->w * qb->w - qa->x * qb->x - qa->y * qb->y - qa->z * qb->z;
	r.x = qa->w * qb->x + qa->x * qb->w + qa->y * qb->z - qa->z * qb->y;
	r.y = qa->w * qb->y - qa->x * qb->z + qa->y * qb->w + qa->z * qb->x;
	r.z = qa->w * qb->z + qa->x * qb->y - qa->y * qb->x + qa->z * qb->w;
	*out = r;
}

void rdQuat_MulAcc(rdQuat* qa, rdQuat* qb)
{
	rdQuat_Mul(qa, qa, qb);
}

flex_t rdQuat_Dot(const rdQuat* qa, const rdQuat* qb)
{
	return qa->x * qb->x + qa->y * qb->y + qa->z * qb->z + qa->w * qb->w;
}

flex_t rdQuat_LenSq(const rdQuat* q)
{
	return rdQuat_Dot(q, q);
}

void rdQuat_Conjugate(rdQuat* out, const rdQuat* q)
{
	out->w =  q->w;
	out->x = -q->x;
	out->y = -q->y;
	out->z = -q->z;
}

void rdQuat_ConjugateAcc(rdQuat* q)
{
	q->x = -q->x;
	q->y = -q->y;
	q->z = -q->z;
}

void rdQuat_TransformVector(rdVector3* out, const rdQuat* q, const rdVector3* v)
{
	rdVector3 qv, t, c;
	rdVector_Set3(&qv, q->x, q->y, q->z);

	// t = 2 * cross(qv, v);
	// out = v + w * t + cross(qv, t)
	rdVector_Cross3(&t, &qv, v);
	rdVector_Scale3Acc(&t, 2.0f);
	rdVector_Cross3(&c, &qv, &t);

	rdVector3 r = *v;
	rdVector_MultAcc3(&r, &t, q->w);
	rdVector_Add3Acc(&r, &c);
	*out = r;
}

void rdQuat_ToMatrix(rdMatrix34* out, const rdQuat* q)
{
	flex_t lenSq = rdQuat_LenSq(q);
	flex_t s = (lenSq > RDQUAT_EPSILON) ? 2.0f / lenSq : 0.0f;

	flex_t xx = q->x * q->x * s, yy = q->y * q->y * s, zz = q->z * q->z * s;
	flex_t xy = q->x * q->y * s, xz = q->x * q->z * s, yz = q->y * q->z * s;
	flex_t wx = q->w * q->x * s, wy = q->w * q->y * s, wz = q->w * q->z * s;

	out->rvec.x = 1.0f - (yy + zz);
	out->rvec.y = xy + wz;
	out->rvec.z = xz - wy;

	out->lvec.x = xy - wz;
	out->lvec.y = 1.0f - (xx + zz);
	out->lvec.z = yz + wx;

	out->uvec.x = xz + wy;
	out->uvec.y = yz - wx;
	out->uvec.z = 1.0f - (xx + yy);

	rdVector_Zero3(&out->scale);
}

void rdQuat_ToMatrixPos(rdMatrix34* out, const rdQuat* q, const rdVector3* pos)
{
	rdQuat_ToMatrix(out, q);
	rdVector_Copy3(&out->scale, pos);
}

void rdQuat_Slerp(rdQuat* out, const rdQuat* qa, const rdQuat* qb, const float c)
{
	flex_t comega = rdQuat_Dot(qa, qb);
	rdQuat q2 = *qb;
	if (comega < 0.0f)
	{
		comega = -comega;
		rdQuat_Set(&q2, -qb->x, -qb->y, -qb->z, -qb->w);
	}

	flex_t k1, k2;
	if (1.0f - comega > RDQUAT_EPSILON)
	{
		// todo: use stdMath_SinCos?
		flex_t omega = acosf(comega);
		flex_t invSin = 1.0f / sinf(omega);
		k1 = sinf((1.0f - c) * omega) * invSin;
		k2 = sinf(c * omega) * invSin;
	}
	else
	{
		k1 = 1.0f - c;
		k2 = c;
	}

	out->x = qa->x * k1 + q2.x * k2;
	out->y = qa->y * k1 + q2.y * k2;
	out->z = qa->z * k1 + q2.z * k2;
	out->w = qa->w * k1 + q2.w * k2;
}

void rdQuat_Nlerp(rdQuat* out, const rdQuat* qa, const rdQuat* qb, const flex_t c)
{
	rdQuat r = *qa;
	rdQuat_Set(&r, r.x * (1.0f - c), r.y * (1.0f - c), r.z * (1.0f - c), r.w * (1.0f - c));
	rdQuat_BlendAcc(&r, qb, c);
	rdQuat_NormalizeAcc(&r);
	*out = r;
}

void rdQuat_BlendAcc(rdQuat* acc, const rdQuat* q, flex_t weight)
{
	if (rdQuat_Dot(acc, q) < 0.0f)
		weight = -weight;
	acc->x += q->x * weight;
	acc->y += q->y * weight;
	acc->z += q->z * weight;
	acc->w += q->w * weight;
}

flex_t rdQuat_NormalizeAcc(rdQuat* q)
{
	flex_t len = sqrtf(rdQuat_LenSq(q));
	if (len < RDQUAT_EPSILON)
	{
		rdQuat_Identity(q);
		return 0.0f;
	}
	flex_t inv = 1.0f / len;
	q->x *= inv;
	q->y *= inv;
	q->z *= inv;
	q->w *= inv;
	return len;
}

void rdQuat_Inverse(rdQuat* out, const rdQuat* q)
{
	flex_t norm = rdQuat_LenSq(q);
	if (norm < RDQUAT_EPSILON)
	{
		rdQuat_Identity(out);
		return;
	}
	out->w = q->w / norm;
	out->x = -q->x / norm;
	out->y = -q->y / norm;
	out->z = -q->z / norm;
}

int rdQuat_IsZero(const rdQuat* q)
{
	return (q->x == 0.0 && q->y == 0.0 && q->z == 0.0 && q->w == 0.0);
}
