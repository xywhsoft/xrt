#ifndef XRT_INT128_H
#define XRT_INT128_H

#include <xrt/core.h>

#if defined(XRT_FEATURE_INT128) && !defined(XRT_FEATURE_NUMBER_INTEGER)
	#error "XRT_FEATURE_INT128 requires XRT_FEATURE_NUMBER_INTEGER"
#endif

#define XRT_INT128_TEXT_CAPACITY 132u

#if defined(XRT_FEATURE_INT128)

/* 受检运算返回状态，失败时保留输出。 */
typedef enum xint128status {
	XINT128_OK = 0,
	XINT128_INVALID_ARGUMENT,
	XINT128_OVERFLOW,
	XINT128_DIVISION_BY_ZERO,
	XINT128_INVALID_SHIFT
} xint128status;

XRT_EXTERN_C_BEGIN

/* 比较的两个输入均须非空，结果为 -1、0 或 1。 */
XRT_API int32 xrtInt128Compare(const xint128* pLeft, const xint128* pRight);
XRT_API int32 xrtUInt128Compare(const xuint128* pLeft, const xuint128* pRight);

XRT_API xint128status xrtInt128Add(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Sub(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Mul(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Neg(const xint128* pValue, xint128* pResult);
XRT_API xint128status xrtUInt128Add(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);
XRT_API xint128status xrtUInt128Sub(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);
XRT_API xint128status xrtUInt128Mul(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);

/* 商向零截断。商和余数至少请求一项，两个输出不得重叠。 */
XRT_API xint128status xrtInt128DivRem(const xint128* pLeft, const xint128* pRight,
	xint128* pQuotient, xint128* pRemainder);
XRT_API xint128status xrtUInt128DivRem(const xuint128* pLeft, const xuint128* pRight,
	xuint128* pQuotient, xuint128* pRemainder);

/* 移位计数须在 0..127 内。有符号左移要求非负，右移保留符号。 */
XRT_API xint128status xrtInt128ShiftLeft(const xint128* pValue, uint64 iBits, xint128* pResult);
XRT_API xint128status xrtInt128ShiftRight(const xint128* pValue, uint64 iBits, xint128* pResult);
XRT_API xint128status xrtUInt128ShiftLeft(const xuint128* pValue, uint64 iBits, xuint128* pResult);
XRT_API xint128status xrtUInt128ShiftRight(const xuint128* pValue, uint64 iBits, xuint128* pResult);

XRT_API xint128status xrtInt128And(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Or(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Xor(const xint128* pLeft, const xint128* pRight, xint128* pResult);
XRT_API xint128status xrtInt128Not(const xint128* pValue, xint128* pResult);
XRT_API xint128status xrtUInt128And(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);
XRT_API xint128status xrtUInt128Or(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);
XRT_API xint128status xrtUInt128Xor(const xuint128* pLeft, const xuint128* pRight, xuint128* pResult);
XRT_API xint128status xrtUInt128Not(const xuint128* pValue, xuint128* pResult);

XRT_API xint128status xrtInt128FromInt64(int64 iValue, xint128* pResult);
XRT_API xint128status xrtInt128ToInt64(const xint128* pValue, int64* pResult);
XRT_API xint128status xrtUInt128FromUInt64(uint64 iValue, xuint128* pResult);
XRT_API xint128status xrtUInt128ToUInt64(const xuint128* pValue, uint64* pResult);
XRT_API xint128status xrtInt128FromUInt128(const xuint128* pValue, xint128* pResult);
XRT_API xint128status xrtUInt128FromInt128(const xint128* pValue, xuint128* pResult);

/* 沿用 number.h 的基数、标志、缓冲区与错误契约。 */
XRT_API bool xrtInt128Parse(xstrview Text, uint32 iBase, uint32 iFlags, xint128* pValue);
XRT_API bool xrtUInt128Parse(xstrview Text, uint32 iBase, uint32 iFlags, xuint128* pValue);
XRT_API bool xrtInt128Write(const xint128* pValue, uint32 iBase,
	char* sOutput, size_t iCapacity, size_t* pOutputSize, uint32 iFlags);
XRT_API bool xrtUInt128Write(const xuint128* pValue, uint32 iBase,
	char* sOutput, size_t iCapacity, size_t* pOutputSize, uint32 iFlags);
XRT_API str xrtInt128String(const xint128* pValue, uint32 iBase, uint32 iFlags);
XRT_API str xrtUInt128String(const xuint128* pValue, uint32 iBase, uint32 iFlags);

XRT_EXTERN_C_END
#endif
#endif
