#define XRT_MODULE_XLON_SCAN
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#if !defined(XRT_FEATURE_XLON_SCAN) || defined(XRT_FEATURE_XLON_READ) || \
	defined(XRT_FEATURE_VALUE) || defined(XRT_FEATURE_VALUE_CONTAINER)
	#error "XLON scans must build without the DOM or Value runtime"
#endif

#include "../xlon/test_xlon_scan.c"
