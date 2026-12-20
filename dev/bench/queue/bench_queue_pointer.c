#define XRT_FEATURE_QUEUE_SPSC
#include "bench_queue.h"



/* 连续压入当前生产者的非空指针值。 */
static bool __benchSPSCProducer(xbenchjob* pJob)
{
	for ( uint32 i = 0; i < pJob->Count; i++ ) {
		ptr pItem = (ptr)(uintptr_t)(pJob->Base + i + 1u);
		xqueueresult Result;

		while ( (Result = xrtSPSCQueueTryPush(pJob->Queue, pItem)) != XQUEUE_OK ) {
			if ( (Result != XQUEUE_FULL) || !__benchRetry(pJob) ) return false;
		}
	}
	xrtSPSCQueueClose(pJob->Queue);
	return true;
}



/* 只在消费结束时写入线程私有的计数，避免逐项争用共享计数器。 */
static bool __benchSPSCConsumer(xbenchjob* pJob)
{
	uint64 iConsumed = 0;

	for ( ;; ) {
		ptr pItem;
		xqueueresult Result = xrtSPSCQueueTryPop(pJob->Queue, &pItem);

		if ( Result == XQUEUE_OK ) {
			if ( !pItem ) return false;
			iConsumed++;
		} else if ( Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 连续压入当前生产者的非空指针值。 */
static bool __benchMPSCProducer(xbenchjob* pJob)
{
	for ( uint32 i = 0; i < pJob->Count; i++ ) {
		ptr pItem = (ptr)(uintptr_t)(pJob->Base + i + 1u);
		xqueueresult Result;

		while ( (Result = xrtMPSCQueueTryPush(pJob->Queue, pItem)) != XQUEUE_OK ) {
			if ( (Result != XQUEUE_FULL) || !__benchRetry(pJob) ) return false;
		}
	}
	return true;
}



/* 只在消费结束时写入线程私有的计数，避免逐项争用共享计数器。 */
static bool __benchMPSCConsumer(xbenchjob* pJob)
{
	uint64 iConsumed = 0;

	for ( ;; ) {
		ptr pItem;
		xqueueresult Result = xrtMPSCQueueTryPop(pJob->Queue, &pItem);

		if ( Result == XQUEUE_OK ) {
			if ( !pItem ) return false;
			iConsumed++;
		} else if ( Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 生成一批指针，部分提交时仅重试尚未发布的后缀。 */
static bool __benchMPSCBatchProducer(xbenchjob* pJob)
{
	uint32 iIndex = 0;

	while ( iIndex < pJob->Count ) {
		uint32 iRemain = pJob->Count - iIndex;
		uint32 iChunk = iRemain < pJob->BatchSize ? iRemain : pJob->BatchSize;
		size_t iOffset = 0;

		for ( uint32 i = 0; i < iChunk; i++ ) {
			pJob->Items[i] = (ptr)(uintptr_t)(pJob->Base + iIndex + i + 1u);
		}
		while ( iOffset < iChunk ) {
			xqueuebatchresult Batch = xrtMPSCQueuePushBatch(
				pJob->Queue, pJob->Items + iOffset, iChunk - iOffset);

			if ( Batch.Result == XQUEUE_OK ) {
				if ( !Batch.Count || (Batch.Count > iChunk - iOffset) ) return false;
				iOffset += Batch.Count;
			} else if ( (Batch.Result != XQUEUE_FULL) || !__benchRetry(pJob) ) {
				return false;
			}
		}
		iIndex += iChunk;
	}
	return true;
}



/* 校验批量消费的指针并在排空后交回总数。 */
static bool __benchMPSCBatchConsumer(xbenchjob* pJob)
{
	uint64 iConsumed = 0;

	for ( ;; ) {
		xqueuebatchresult Batch = xrtMPSCQueuePopBatch(
			pJob->Queue, pJob->Items, pJob->BatchSize);

		if ( Batch.Result == XQUEUE_OK ) {
			if ( !Batch.Count || (Batch.Count > pJob->BatchSize) ) return false;
			for ( size_t i = 0; i < Batch.Count; i++ ) {
				if ( !pJob->Items[i] ) return false;
			}
			iConsumed += Batch.Count;
		} else if ( Batch.Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Batch.Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 连续压入当前生产者的非空指针值。 */
static bool __benchMPMCProducer(xbenchjob* pJob)
{
	for ( uint32 i = 0; i < pJob->Count; i++ ) {
		ptr pItem = (ptr)(uintptr_t)(pJob->Base + i + 1u);
		xqueueresult Result;

		while ( (Result = xrtMPMCQueueTryPush(pJob->Queue, pItem)) != XQUEUE_OK ) {
			if ( (Result != XQUEUE_FULL) || !__benchRetry(pJob) ) return false;
		}
	}
	return true;
}



/* 只在消费结束时写入线程私有的计数，避免逐项争用共享计数器。 */
static bool __benchMPMCConsumer(xbenchjob* pJob)
{
	uint64 iConsumed = 0;

	for ( ;; ) {
		ptr pItem;
		xqueueresult Result = xrtMPMCQueueTryPop(pJob->Queue, &pItem);

		if ( Result == XQUEUE_OK ) {
			if ( !pItem ) return false;
			iConsumed++;
		} else if ( Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 生成一批指针，部分提交时仅重试尚未发布的后缀。 */
static bool __benchMPMCBatchProducer(xbenchjob* pJob)
{
	uint32 iIndex = 0;

	while ( iIndex < pJob->Count ) {
		uint32 iRemain = pJob->Count - iIndex;
		uint32 iChunk = iRemain < pJob->BatchSize ? iRemain : pJob->BatchSize;
		size_t iOffset = 0;

		for ( uint32 i = 0; i < iChunk; i++ ) {
			pJob->Items[i] = (ptr)(uintptr_t)(pJob->Base + iIndex + i + 1u);
		}
		while ( iOffset < iChunk ) {
			xqueuebatchresult Batch = xrtMPMCQueuePushBatch(
				pJob->Queue, pJob->Items + iOffset, iChunk - iOffset);

			if ( Batch.Result == XQUEUE_OK ) {
				if ( !Batch.Count || (Batch.Count > iChunk - iOffset) ) return false;
				iOffset += Batch.Count;
			} else if ( (Batch.Result != XQUEUE_FULL) || !__benchRetry(pJob) ) {
				return false;
			}
		}
		iIndex += iChunk;
	}
	return true;
}



/* 校验批量消费的指针并在排空后交回总数。 */
static bool __benchMPMCBatchConsumer(xbenchjob* pJob)
{
	uint64 iConsumed = 0;

	for ( ;; ) {
		xqueuebatchresult Batch = xrtMPMCQueuePopBatch(
			pJob->Queue, pJob->Items, pJob->BatchSize);

		if ( Batch.Result == XQUEUE_OK ) {
			if ( !Batch.Count || (Batch.Count > pJob->BatchSize) ) return false;
			for ( size_t i = 0; i < Batch.Count; i++ ) {
				if ( !pJob->Items[i] ) return false;
			}
			iConsumed += Batch.Count;
		} else if ( Batch.Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Batch.Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 在开始计时前选定具体接口，单项和批量分别独立测量。 */
static int __benchRun(
	xbenchqueue Kind,
	uint32 iCapacity,
	uint32 iProducers,
	uint32 iConsumers,
	uint32 iCount,
	uint32 iBatchSize,
	uint64_t* pElapsedNs
)
{
	xbenchplan Plan = { 0 };

	Plan.Kind = Kind;
	if ( Kind == BENCH_SPSC ) {
		Plan.Producer = __benchSPSCProducer;
		Plan.Consumer = __benchSPSCConsumer;
	} else if ( Kind == BENCH_MPSC ) {
		Plan.Producer = iBatchSize ? __benchMPSCBatchProducer : __benchMPSCProducer;
		Plan.Consumer = iBatchSize ? __benchMPSCBatchConsumer : __benchMPSCConsumer;
	} else {
		Plan.Producer = iBatchSize ? __benchMPMCBatchProducer : __benchMPMCProducer;
		Plan.Consumer = iBatchSize ? __benchMPMCBatchConsumer : __benchMPMCConsumer;
	}
	return __benchExecute(&Plan, iCapacity, iProducers, iConsumers, iCount, iBatchSize, pElapsedNs);
}



/* 解析测量矩阵并依次输出所有队列吞吐量指标。 */
int main(int argc, char** argv)
{
	uint32 iItemsPerProducer = xbenchArgU32(argc, argv, 1, 500000u);
	uint32 iCapacity = xbenchArgU32(argc, argv, 2, 4096u);
	uint32 iMpscProducers = xbenchArgU32(argc, argv, 3, 4u);
	uint32 iMpmcProducers = xbenchArgU32(argc, argv, 4, 4u);
	uint32 iMpmcConsumers = xbenchArgU32(argc, argv, 5, 4u);
	uint32 iBatchSize = xbenchArgU32(argc, argv, 6, 32u);
	uint64_t iSpscElapsedNs = 0u;
	uint64_t iMpscElapsedNs = 0u;
	uint64_t iMpmcElapsedNs = 0u;
	uint64_t iMpscBatchElapsedNs = 0u;
	uint64_t iMpmcBatchElapsedNs = 0u;
	uint64_t iSpscItems;
	uint64_t iMpscItems;
	uint64_t iMpmcItems;

	if ( iItemsPerProducer == 0u ) {
		iItemsPerProducer = 500000u;
	}
	if ( iCapacity == 0u ) {
		iCapacity = 4096u;
	}
	if ( iMpscProducers == 0u ) {
		iMpscProducers = 4u;
	}
	if ( iMpmcProducers == 0u ) {
		iMpmcProducers = 4u;
	}
	if ( iMpmcConsumers == 0u ) {
		iMpmcConsumers = 4u;
	}
	if ( iBatchSize == 0u ) {
		iBatchSize = 32u;
	}

	printf("xrt queue bench bench_queue_pointer\n");
	printf("items_per_producer=%" PRIu32 "\n", iItemsPerProducer);
	printf("capacity=%" PRIu32 "\n", iCapacity);
	printf("mpsc_producers=%" PRIu32 "\n", iMpscProducers);
	printf("mpmc_producers=%" PRIu32 "\n", iMpmcProducers);
	printf("mpmc_consumers=%" PRIu32 "\n", iMpmcConsumers);
	printf("batch_size=%" PRIu32 "\n", iBatchSize);

	xbenchApplyCpuPinFromEnv();

	if ( __benchRun(BENCH_SPSC, iCapacity, 1u, 1u, iItemsPerProducer, 0u, &iSpscElapsedNs) != 0 ) {
		fprintf(stderr, "spsc bench failed\n");
		return 2;
	}
	if ( __benchRun(BENCH_MPSC, iCapacity, iMpscProducers, 1u, iItemsPerProducer, 0u, &iMpscElapsedNs) != 0 ) {
		fprintf(stderr, "mpsc bench failed\n");
		return 3;
	}
	if ( __benchRun(BENCH_MPMC, iCapacity, iMpmcProducers, iMpmcConsumers, iItemsPerProducer, 0u, &iMpmcElapsedNs) != 0 ) {
		fprintf(stderr, "mpmc bench failed\n");
		return 4;
	}
	if ( __benchRun(BENCH_MPSC, iCapacity, iMpscProducers, 1u, iItemsPerProducer, iBatchSize, &iMpscBatchElapsedNs) != 0 ) {
		fprintf(stderr, "mpsc batch bench failed\n");
		return 5;
	}
	if ( __benchRun(BENCH_MPMC, iCapacity, iMpmcProducers, iMpmcConsumers, iItemsPerProducer, iBatchSize, &iMpmcBatchElapsedNs) != 0 ) {
		fprintf(stderr, "mpmc batch bench failed\n");
		return 6;
	}

	iSpscItems = (uint64_t)iItemsPerProducer;
	iMpscItems = (uint64_t)iMpscProducers * (uint64_t)iItemsPerProducer;
	iMpmcItems = (uint64_t)iMpmcProducers * (uint64_t)iItemsPerProducer;

	xbenchPrintMetricU64("spsc_items", iSpscItems);
	xbenchPrintMetricU64("spsc_elapsed_ns", iSpscElapsedNs);
	xbenchPrintMetricDouble("spsc_items_per_sec", xbenchSafeRate(iSpscItems, iSpscElapsedNs));

	xbenchPrintMetricU64("mpsc_items", iMpscItems);
	xbenchPrintMetricU64("mpsc_elapsed_ns", iMpscElapsedNs);
	xbenchPrintMetricDouble("mpsc_items_per_sec", xbenchSafeRate(iMpscItems, iMpscElapsedNs));
	xbenchPrintMetricU64("mpsc_batch_size", iBatchSize);
	xbenchPrintMetricU64("mpsc_batch_items", iMpscItems);
	xbenchPrintMetricU64("mpsc_batch_elapsed_ns", iMpscBatchElapsedNs);
	xbenchPrintMetricDouble("mpsc_batch_items_per_sec", xbenchSafeRate(iMpscItems, iMpscBatchElapsedNs));

	xbenchPrintMetricU64("mpmc_items", iMpmcItems);
	xbenchPrintMetricU64("mpmc_elapsed_ns", iMpmcElapsedNs);
	xbenchPrintMetricDouble("mpmc_items_per_sec", xbenchSafeRate(iMpmcItems, iMpmcElapsedNs));
	xbenchPrintMetricU64("mpmc_batch_size", iBatchSize);
	xbenchPrintMetricU64("mpmc_batch_items", iMpmcItems);
	xbenchPrintMetricU64("mpmc_batch_elapsed_ns", iMpmcBatchElapsedNs);
	xbenchPrintMetricDouble("mpmc_batch_items_per_sec", xbenchSafeRate(iMpmcItems, iMpmcBatchElapsedNs));

	return 0;
}
