#define XRT_MODULE_JSON_SCAN
#define XRT_MODULE_MEMORY_STATS
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#if !defined(XRT_FEATURE_JSON_SCAN) || defined(XRT_FEATURE_JSON_READ) || \
	defined(XRT_FEATURE_VALUE) || defined(XRT_FEATURE_VALUE_CONTAINER) || \
	defined(XRT_FEATURE_JSON_WRITE) || defined(XRT_FEATURE_JSON_FILE) || \
	defined(XRT_FEATURE_FILE) || defined(XRT_FEATURE_PATH)
	#error "JSON scans must build without DOM, Value, writers or file I/O"
#endif
#include "../json/test_json_scan.c"
