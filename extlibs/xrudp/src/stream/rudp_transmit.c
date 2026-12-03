#include "../internal/xrudp_transmit.h"
#include <xrt/memory.h>
#include <string.h>

#define XRUDP__TRANSMIT_LEVELS 8

struct xrudptransmit {
	uint64_t Base, End, Highest, Limit, Pending;
	size_t Allocation;
	uint32_t Capacity, Levels;
	bool FinQueued, FinSent, FinAcked, FinReady, Cancelled;
	unsigned char* Acked;
	unsigned char* Sent;
	unsigned char* Ready[XRUDP__TRANSMIT_LEVELS];
	size_t LevelBytes[XRUDP__TRANSMIT_LEVELS];
	unsigned char Data[];
};

static uint32_t xrudp__transmit_capacity(uint32_t capacity)
{
	if (capacity == 0) capacity = XRUDP_TRANSMIT_CAPACITY_DEFAULT;
	return capacity >= XRUDP_TRANSMIT_CAPACITY_MIN && capacity <= XRUDP_TRANSMIT_CAPACITY_MAX &&
		(capacity & (capacity - 1)) == 0 ? capacity : 0;
}

static size_t xrudp__transmit_slot(const xrudptransmit* t, uint64_t offset)
{
	return (size_t)(offset & (t->Capacity - 1));
}

static size_t xrudp__transmit_span(size_t slot, uint64_t remaining)
{
	size_t width = 8 - slot % 8;
	return remaining < width ? (size_t)remaining : width;
}

static unsigned char xrudp__transmit_mask(size_t slot, size_t width)
{
	return (unsigned char)(((1u << width) - 1u) << (slot % 8));
}

static size_t xrudp__transmit_first_bit(unsigned int bits)
{
	size_t bit = 0;
	while ((bits & (1u << bit)) == 0) ++bit;
	return bit;
}

/* A parent bit changes only when its child byte crosses zero. */
static void xrudp__transmit_ready(xrudptransmit* t, size_t byte, unsigned char value)
{
	for (size_t level = 0; level < t->Levels; ++level) {
		unsigned char before = t->Ready[level][byte];
		t->Ready[level][byte] = value;
		if ((value == 0) == (before == 0) || level + 1 == t->Levels) break;
		unsigned char mask = (unsigned char)(1u << (byte % 8));
		byte /= 8;
		unsigned char parent = t->Ready[level + 1][byte];
		value = value != 0 ? (unsigned char)(parent | mask) : (unsigned char)(parent & ~mask);
	}
}

static size_t xrudp__transmit_run(const xrudptransmit* t, const unsigned char* bits,
	uint64_t offset, size_t size, bool set)
{
	size_t run = 0;
	while (run < size) {
		size_t slot = xrudp__transmit_slot(t, offset + run);
		if (slot % 8 == 0 && size - run >= 64 && t->Capacity - slot >= 64) {
			uint64_t word;
			memcpy(&word, bits + slot / 8, sizeof(word));
			if (word == (set ? UINT64_MAX : 0u)) { run += 64; continue; }
		}
		size_t width = xrudp__transmit_span(slot, size - run);
		unsigned int byte = bits[slot / 8];
		unsigned int mismatch = (set ? ~byte : byte) & xrudp__transmit_mask(slot, width);
		if (mismatch != 0) return run + xrudp__transmit_first_bit(mismatch) - slot % 8;
		run += width;
	}
	return run;
}

static size_t xrudp__transmit_count(unsigned int byte)
{
	byte -= (byte >> 1) & 0x55u;
	byte = (byte & 0x33u) + ((byte >> 2) & 0x33u);
	return (byte + (byte >> 4)) & 0x0fu;
}

/* Hierarchical readiness avoids scanning a MiB of unrelated in-flight bytes
 * for every one-byte retransmission. At most eight levels with eight bits. */
static bool xrudp__transmit_find(const xrudptransmit* t, size_t level,
	size_t start, size_t* output)
{
	size_t byte = start / 8;
	unsigned int available;
	if (byte >= t->LevelBytes[level]) return false;
	available = t->Ready[level][byte] & (0xffu << (start % 8));
	if (available == 0) {
		if (level + 1 >= t->Levels || !xrudp__transmit_find(t, level + 1, byte + 1, &byte)) return false;
		available = t->Ready[level][byte];
	}
	*output = byte * 8 + xrudp__transmit_first_bit(available);
	return true;
}

xrudpresult xrtRudpTransmitAllocationSize(uint32_t capacity, size_t* output)
{
	size_t size, level;
	capacity = xrudp__transmit_capacity(capacity);
	if (capacity == 0 || output == NULL) return XRUDP_ARGUMENT;
	size = sizeof(xrudptransmit) + capacity + capacity / 4;
	level = capacity / 8;
	for (;;) { size += level; if (level == 1) break; level = (level + 7) / 8; }
	*output = size;
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitCreate(uint32_t capacity, uint64_t limit, xrudptransmit** output)
{
	xrudptransmit* t;
	size_t allocation, level;
	unsigned char* next;
	capacity = xrudp__transmit_capacity(capacity);
	if (capacity == 0 || output == NULL) return XRUDP_ARGUMENT;
	(void)xrtRudpTransmitAllocationSize(capacity, &allocation);
	t = (xrudptransmit*)xrtMalloc(allocation);
	if (t == NULL) return XRUDP_NO_MEMORY;
	memset(t, 0, allocation);
	t->Allocation = allocation; t->Capacity = capacity; t->Limit = limit;
	t->Acked = t->Data + capacity; t->Sent = t->Acked + capacity / 8;
	next = t->Sent + capacity / 8; level = capacity / 8;
	for (;;) {
		t->Ready[t->Levels] = next; t->LevelBytes[t->Levels++] = level; next += level;
		if (level == 1) break;
		level = (level + 7) / 8;
	}
	*output = t;
	return XRUDP_OK;
}

void xrtRudpTransmitDestroy(xrudptransmit* t)
{
	if (t != NULL) { xrtSecureZero(t, t->Allocation); xrtFree(t); }
}

xrudpresult xrtRudpTransmitState(const xrudptransmit* t, xrudptransmitstate* output)
{
	xrudptransmitstate s;
	if (t == NULL || output == NULL) return XRUDP_ARGUMENT;
	memset(&s, 0, sizeof(s));
	s.BaseOffset = t->Base; s.QueuedEnd = t->End; s.HighestSent = t->Highest;
	s.PeerLimit = t->Limit; s.PendingBytes = t->Pending; s.Capacity = t->Capacity;
	s.FinQueued = t->FinQueued ? 1u : 0u; s.FinSent = t->FinSent ? 1u : 0u;
	s.FinAcknowledged = t->FinAcked ? 1u : 0u; s.Cancelled = t->Cancelled ? 1u : 0u;
	*output = s;
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitWrite(xrudptransmit* t, const void* data, size_t size, size_t* written)
{
	size_t count;
	if (written != NULL) *written = 0;
	if (t == NULL || written == NULL || (data == NULL && size != 0)) return XRUDP_ARGUMENT;
	if (t->Cancelled || t->FinQueued) return XRUDP_CLOSED;
	count = t->Capacity - (size_t)(t->End - t->Base);
	if (count > size) count = size;
	if (size != 0 && count == 0) return XRUDP_BACKPRESSURE;
	if (count > UINT64_MAX - t->End) return XRUDP_LIMIT;
	if (count != 0) {
		size_t slot = xrudp__transmit_slot(t, t->End);
		size_t first = t->Capacity - slot;
		if (first > count) first = count;
		memcpy(t->Data + slot, data, first);
		if (count > first) memcpy(t->Data, (const unsigned char*)data + first, count - first);
	}
	for (size_t i = 0; i < count;) {
		size_t slot = xrudp__transmit_slot(t, t->End + i);
		size_t width = xrudp__transmit_span(slot, count - i);
		size_t byte = slot / 8;
		xrudp__transmit_ready(t, byte, t->Ready[0][byte] | xrudp__transmit_mask(slot, width));
		i += width;
	}
	t->End += count; t->Pending += count; *written = count;
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitMessageWrite(xrudptransmit* t, const void* data, size_t size)
{
	if (t == NULL || (data == NULL && size != 0)) return XRUDP_ARGUMENT;
	if (t->Cancelled || t->FinQueued) return XRUDP_CLOSED;
	if (size > t->Capacity - 4u) return XRUDP_LIMIT;
	size_t total = size + 4;
	if (total > UINT64_MAX - t->End) return XRUDP_LIMIT;
	if (total > t->Capacity - (size_t)(t->End - t->Base)) return XRUDP_BACKPRESSURE;
	unsigned char header[4];
	for (size_t i = 0; i < 4; ++i) header[3 - i] = (unsigned char)((uint32_t)size >> (i * 8));
	/* All bounds and terminal state checked before either copy. Serialized
	 * ownership makes both ordinary writes infallible and unobservable apart. */
	size_t written;
	(void)xrtRudpTransmitWrite(t, header, sizeof(header), &written);
	(void)xrtRudpTransmitWrite(t, data, size, &written);
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitRestart(xrudptransmit* t, uint64_t limit)
{
	if (t == NULL) return XRUDP_ARGUMENT;
	if (!t->Cancelled && !(t->FinQueued && t->FinAcked && t->Base == t->End) &&
		(t->Base != 0 || t->End != 0 || t->Highest != 0 || t->FinQueued)) return XRUDP_BACKPRESSURE;
	xrtSecureZero(t->Data, t->Allocation - sizeof(*t));
	t->Base = t->End = t->Highest = t->Pending = 0; t->Limit = limit;
	t->FinQueued = t->FinSent = t->FinAcked = t->FinReady = t->Cancelled = false;
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitFinish(xrudptransmit* t)
{
	if (t == NULL) return XRUDP_ARGUMENT;
	if (t->Cancelled) return XRUDP_CLOSED;
	if (t->FinQueued) return XRUDP_DUPLICATE;
	t->FinQueued = t->FinReady = true;
	return XRUDP_OK;
}

xrudpresult xrtRudpTransmitSetLimit(xrudptransmit* t, uint64_t limit)
{
	if (t == NULL) return XRUDP_ARGUMENT;
	if (t->Cancelled) return XRUDP_CLOSED;
	if (limit <= t->Limit) return XRUDP_DUPLICATE;
	t->Limit = limit;
	return XRUDP_OK;
}

xrudpresult xrudp__transmit_describe(const xrudptransmit* t, bool probe,
	size_t capacity, xrudptransmitframe* frame)
{
	xrudptransmitframe next;
	size_t slot = 0;
	bool found = false;
	uint64_t end;
	if (t == NULL || capacity == 0 || frame == NULL) return XRUDP_ARGUMENT;
	if (t->Cancelled) return XRUDP_CLOSED;
	memset(&next, 0, sizeof(next));
	if (probe && t->Base < t->End) { next.Offset = t->Base; found = true; }
	else if (t->Base < t->End) {
		size_t baseSlot = xrudp__transmit_slot(t, t->Base);
		found = xrudp__transmit_find(t, 0, baseSlot, &slot) || xrudp__transmit_find(t, 0, 0, &slot);
		if (found) next.Offset = t->Base + ((slot - baseSlot) & (t->Capacity - 1));
	}
	if (capacity > XRUDP_STREAM_CHUNK_MAX) capacity = XRUDP_STREAM_CHUNK_MAX;
	if (found && next.Offset < t->Limit) {
		uint64_t available = (t->End < t->Limit ? t->End : t->Limit) - next.Offset;
		if (capacity > available) capacity = (size_t)available;
		/* Acknowledging a range clears its readiness before it can be read again. */
		next.Size = (uint32_t)xrudp__transmit_run(t, probe ? t->Acked : t->Ready[0], next.Offset, capacity, !probe);
	}
	end = next.Offset + next.Size;
	if (t->FinQueued && !t->FinAcked && (probe || t->FinReady) && t->End <= t->Limit) {
		if (next.Size == 0) { next.Offset = end = t->End; }
		if (end == t->End) next.Fin = 1;
	}
	if (next.Size == 0 && !next.Fin) return XRUDP_BACKPRESSURE;
	next.HighestDelta = end > t->Highest ? end - t->Highest : 0;
	*frame = next;
	return XRUDP_OK;
}

void xrudp__transmit_copy(const xrudptransmit* t, uint64_t offset, void* output, size_t size)
{
	if (size == 0) return;
	size_t slot = xrudp__transmit_slot(t, offset), first = t->Capacity - slot;
	if (first > size) first = size;
	memcpy(output, t->Data + slot, first);
	if (size > first) memcpy((unsigned char*)output + first, t->Data, size - first);
}

xrudpresult xrtRudpTransmitPeek(const xrudptransmit* t, bool probe,
	void* output, size_t capacity, xrudptransmitframe* frame)
{
	if (output == NULL) return XRUDP_ARGUMENT;
	xrudptransmitframe next;
	if (frame == NULL) return XRUDP_ARGUMENT;
	xrudpresult result = xrudp__transmit_describe(t, probe, capacity, &next);
	if (result != XRUDP_OK) return result;
	xrudp__transmit_copy(t, next.Offset, output, next.Size);
	*frame = next;
	return XRUDP_OK;
}

static xrudpresult xrudp__transmit_range(const xrudptransmit* t,
	uint64_t offset, size_t size, bool fin)
{
	if ((!fin && size == 0) || size > XRUDP_STREAM_CHUNK_MAX || size > UINT64_MAX - offset || offset + size > t->End ||
		(fin && (!t->FinQueued || offset + size != t->End))) return XRUDP_ARGUMENT;
	return t->Cancelled ? XRUDP_CLOSED : XRUDP_OK;
}

xrudpresult xrtRudpTransmitMarkSent(xrudptransmit* t, uint64_t offset,
	size_t size, bool fin, xrudptransmitchange* change)
{
	xrudptransmitchange next;
	xrudpresult result;
	bool pending = false;
	uint64_t end;
	if (t == NULL || change == NULL) return XRUDP_ARGUMENT;
	result = xrudp__transmit_range(t, offset, size, fin);
	if (result != XRUDP_OK) return result;
	end = offset + size;
	if (end > t->Limit) return XRUDP_BACKPRESSURE;
	memset(&next, 0, sizeof(next));
	next.HighestDelta = end > t->Highest ? end - t->Highest : 0;
	for (uint64_t i = offset > t->Base ? offset : t->Base; i < end;) {
		size_t slot = xrudp__transmit_slot(t, i);
		size_t width = xrudp__transmit_span(slot, end - i), byte = slot / 8;
		unsigned char active = xrudp__transmit_mask(slot, width) & (unsigned char)~t->Acked[byte];
		if (active != 0) {
			t->Sent[byte] |= active;
			xrudp__transmit_ready(t, byte, t->Ready[0][byte] & (unsigned char)~active);
			pending = true;
		}
		i += width;
	}
	if (fin && !t->FinAcked) { t->FinSent = true; t->FinReady = false; pending = true; }
	t->Highest += next.HighestDelta; *change = next;
	return pending || next.HighestDelta != 0 ? XRUDP_OK : XRUDP_DUPLICATE;
}

xrudpresult xrtRudpTransmitResolve(xrudptransmit* t, uint64_t offset,
	size_t size, bool fin, bool ack, xrudptransmitchange* change)
{
	xrudptransmitchange next;
	xrudpresult result;
	bool progress = false;
	uint64_t end, start;
	if (t == NULL || change == NULL) return XRUDP_ARGUMENT;
	result = xrudp__transmit_range(t, offset, size, fin);
	if (result != XRUDP_OK) return result;
	end = offset + size; start = offset > t->Base ? offset : t->Base;
	if (end > t->Highest || (fin && !t->FinSent)) return XRUDP_ARGUMENT;
	if (start < end && xrudp__transmit_run(t, t->Sent, start, (size_t)(end - start), true) != end - start)
		return XRUDP_ARGUMENT;
	memset(&next, 0, sizeof(next));
	for (uint64_t i = start; i < end;) {
		size_t slot = xrudp__transmit_slot(t, i);
		size_t width = xrudp__transmit_span(slot, end - i), byte = slot / 8;
		unsigned char active = xrudp__transmit_mask(slot, width) & (unsigned char)~t->Acked[byte];
		unsigned char ready = t->Ready[0][byte];
		if (active != 0) {
			if (ack) {
				t->Acked[byte] |= active;
				xrudp__transmit_ready(t, byte, ready & (unsigned char)~active);
				next.NewlyAckedBytes += xrudp__transmit_count(active);
			} else if ((ready & active) != active) {
				xrudp__transmit_ready(t, byte, ready | active);
				progress = true;
			}
		}
		i += width;
	}
	progress |= next.NewlyAckedBytes != 0;
	t->Pending -= next.NewlyAckedBytes;
	if (fin && !t->FinAcked) {
		if (ack) { t->FinAcked = true; t->FinReady = false; next.NewFinAcknowledged = 1; progress = true; }
		else { if (!t->FinReady) progress = true; t->FinReady = true; }
	}
	size_t release = xrudp__transmit_run(t, t->Acked, t->Base, (size_t)(t->End - t->Base), true);
	if (release != 0) {
		size_t slot = xrudp__transmit_slot(t, t->Base), first = t->Capacity - slot;
		if (first > release) first = release;
		memset(t->Data + slot, 0, first);
		if (release > first) memset(t->Data, 0, release - first);
	}
	for (size_t i = 0; i < release;) {
		size_t slot = xrudp__transmit_slot(t, t->Base + i);
		size_t width = xrudp__transmit_span(slot, release - i);
		unsigned char keep = (unsigned char)~xrudp__transmit_mask(slot, width);
		t->Acked[slot / 8] &= keep;
		t->Sent[slot / 8] &= keep;
		i += width;
	}
	t->Base += release; next.ReleasedBytes = release;
	*change = next;
	return progress ? XRUDP_OK : XRUDP_DUPLICATE;
}

xrudpresult xrtRudpTransmitCancel(xrudptransmit* t, xrudptransmitchange* change)
{
	xrudptransmitchange next;
	if (t == NULL || change == NULL) return XRUDP_ARGUMENT;
	memset(&next, 0, sizeof(next));
	if (t->Cancelled) { *change = next; return XRUDP_DUPLICATE; }
	next.ReleasedBytes = t->End - t->Base;
	t->Base = t->End; t->Pending = 0; t->Cancelled = true; t->FinReady = false;
	xrtSecureZero(t->Data, t->Allocation - sizeof(*t));
	*change = next;
	return XRUDP_OK;
}
