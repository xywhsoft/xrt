#define XRT_MODULE_JSON_SCAN
#define XRT_MODULE_MEMORY_STATS
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#if !defined(XRT_FEATURE_JSON_SCAN) || defined(XRT_FEATURE_JSON_READ) || \
	defined(XRT_FEATURE_VALUE) || defined(XRT_FEATURE_VALUE_CONTAINER)
	#error "JSON scans must build without the DOM or Value runtime"
#endif
#include "../json/test_json_scan.c"
