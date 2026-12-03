#define XRT_MODULE_XLONL_SCAN
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#if !defined(XRT_FEATURE_XLONL_SCAN) || !defined(XRT_FEATURE_XLON_SCAN) || \
	defined(XRT_FEATURE_XLONL_READ) || defined(XRT_FEATURE_XLON_READ) || \
	defined(XRT_FEATURE_VALUE) || defined(XRT_FEATURE_VALUE_CONTAINER)
	#error "XLONL scans must build without the DOM or Value runtime"
#endif

#include "../xlonl/test_xlonl_scan.c"
