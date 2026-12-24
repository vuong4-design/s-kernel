/*
 * VideoToolbox's decoder for H.264 and HEVC on the Exynos 9810's MFC (kernel: bsd/dev/hakios.exynos_mfc.c, /dev/hakios-mfc, boot-arg mfc=5),
 * part of libhakios.media.dylib: VideoToolbox decodes for everybody in mediaserverd (see inject_media.c). Registered only when the
 * kernel has made the device; VideoToolbox's software decoders (H264SW.videocodec, VCPHEVC.videocodec) stay registered behind it. A
 * session that cannot have the hardware (another session has it; the block has failed) is refused when it is created, and VideoToolbox
 * goes on to the software decoder.
 *
 * The private ABI, from the decoders of Darwin userland 16.5 (20F66), read from their code, not assumed:
 *   VTRegisterVideoDecoderWithInfo_(codec, info, create): create(codec, allocator, &object), as H264SW.videocodec's (VCPAVCRegisterDecoder).
 *   CMDerivedObjectCreate_(allocator, &vtable, VTVideoDecoderGetClassID_(), &object); vtable: { 0, &base, &decoder } (H264SW's: its data at
 *   0x213c89950).
 *   base: { version 1, the derived storage's size, equal, invalidate, finalize, copyDebugDescription, copyProperty, setProperty, 0, 0 }.
 *   decoder: { version, startSession, decodeFrame, copySupportedPropertyDictionary, setProperties, copySerializableProperties,
 *   canAcceptFormatDescription, finishDelayedFrames, ... }; H264SW's is version 3 with two later functions, which are left NULL here.
 *   startSession(decoder, session, format); decodeFrame(decoder, frameRefCon, sampleBuffer, flags, &infoFlags);
 *   VTDecoderSessionEmitDecodedFrame_(session, frameRefCon, status, infoFlags, imageBuffer) gives a frame back, in display order; it may
 *   come after decodeFrame has returned, and every frame gets its one emission.
 *
 * The samples are length-prefixed NAL units; the block wants Annex B, so each is rewritten, and the parameter sets from the format go
 * first. Pictures are copied by the kernel into a pixel buffer from VideoToolbox's pool (NV12, video range): one copy of a frame, where
 * the software decoder runs on the processor for all of it. Writing straight into an IOSurface is the next step.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/arm/thread_status.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <time.h>

#include "hakios.mfc.h"
#include "s9_p1609_audio_opt.h"

/* VideoToolbox's and CoreMedia's private functions: looked up, none of them is in the SDK's stubs (hakios_mfc_decoder_register) */
static CFTypeID (*VTVideoDecoderGetClassID_)(void);
static void *(*VTVideoDecoderGetCMBaseObject_)(void *decoder);
static OSStatus (*VTDecoderSessionSetPixelBufferAttributes_)(void *session, CFDictionaryRef attributes);
static CVPixelBufferPoolRef (*VTDecoderSessionGetPixelBufferPool_)(void *session);
static OSStatus (*VTDecoderSessionEmitDecodedFrame_)(void *session, void *frame, OSStatus status, uint32_t infoFlags, CVImageBufferRef image);
static OSStatus (*VTRegisterVideoDecoderWithInfo_)(uint32_t codec, CFDictionaryRef info, OSStatus (*create)(uint32_t, CFAllocatorRef, void **));
static OSStatus (*CMDerivedObjectCreate_)(CFAllocatorRef allocator, const void *vtable, CFTypeID classID, void **out);
static void *(*CMBaseObjectGetDerivedStorage_)(void *object);
static const CFStringRef *kVTVideoDecoderList_DecoderID_, *kVTVideoDecoderList_DecoderName_;

#define ERR_COULD_NOT_FIND      (-12906)        /* kVTCouldNotFindVideoDecoderErr */
#define ERR_BAD_DATA            (-12909)        /* kVTVideoDecoderBadDataErr */
#define ERR_MALFUNCTION         (-12911)        /* kVTVideoDecoderMalfunctionErr */
#define PENDING_MAX             64
#define RECENT_FRAMES           6

struct mfc_decoder {
	int fd;
	uint32_t codec;
    unsigned p1573_id,p1573_inputs,p1573_frames,p1573_drops,p1574_supported,p1574_accept,p1574_started;
    uint64_t p1574_created_ns;
	void *session;
	int length_size;
	uint8_t *header;
	size_t header_bytes;
	bool opened;
	bool drained;                   /* the block has finished this instance: the next key frame opens it again */
	uint32_t width, height;
	bool zc;                        /* frames decoded straight into the pool's surfaces (mfc_zc=1) */
	uint32_t zc_stride, zc_rows;
	CVPixelBufferRef slots[32];     /* zero copy: the frames the firmware keeps; each given back when it has let go */
	bool first_done;                /* zero copy: a first frame has gone in: too late to go back to copies */
	CFTypeRef matrix, primaries, transfer;
	CVPixelBufferRef recent[RECENT_FRAMES]; /* the last frames emitted, kept a little (see emit) */
	unsigned recent_at;
	CVPixelBufferRef spare;
	uint32_t next_tag;
	void *pending[PENDING_MAX];     /* frameRefCons not yet shown, by tag % PENDING_MAX */
	bool pending_set[PENDING_MAX];
	uint8_t *stream;
	size_t stream_bytes;
	struct {
		uint64_t win_start_ns;
		uint64_t win_tid;
		uint32_t calls, emits, drops, zc_calls, tid_changes, copy_frames, last_w, last_h, last_ystr, last_uvstr;
		uint64_t copy_rows, copy_bytes, in_bytes;
		uint64_t wall_ns, nal_wall_ns, ioctl_wall_ns, lock_wall_ns, emit_wall_ns;
		uint64_t cpu_us, nal_cpu_us, ioctl_cpu_us, emit_cpu_us;
	} p1607;
};

static unsigned p1573_create_count,p1573_refused_count;
static void
say(const char *format, ...)
{
	char line[512];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

static uint64_t
p1607_self_tid_and_cpu_us(uint64_t *cpu_us_out)
{
	thread_t self = mach_thread_self();
	uint64_t tid = 0;
	uint64_t cpu = 0;

	if (self != MACH_PORT_NULL) {
		thread_identifier_info_data_t ident;
		mach_msg_type_number_t ni = THREAD_IDENTIFIER_INFO_COUNT;
		if (thread_info(self, THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &ni) == KERN_SUCCESS) {
			tid = ident.thread_id;
		}
		thread_basic_info_data_t basic;
		mach_msg_type_number_t nb = THREAD_BASIC_INFO_COUNT;
		if (thread_info(self, THREAD_BASIC_INFO, (thread_info_t)&basic, &nb) == KERN_SUCCESS &&
		    basic.user_time.seconds >= 0 && basic.system_time.seconds >= 0) {
			cpu = ((uint64_t)basic.user_time.seconds + (uint64_t)basic.system_time.seconds) * 1000000ull +
			    (uint64_t)basic.user_time.microseconds + (uint64_t)basic.system_time.microseconds;
		}
		mach_port_deallocate(mach_task_self(), self);
	}
	if (cpu_us_out != NULL) {
		*cpu_us_out = cpu;
	}
	return tid;
}

static uint64_t
p1607_self_cpu_us(void)
{
	thread_t self = mach_thread_self();
	uint64_t cpu = 0;

	if (self != MACH_PORT_NULL) {
		thread_basic_info_data_t basic;
		mach_msg_type_number_t nb = THREAD_BASIC_INFO_COUNT;
		if (thread_info(self, THREAD_BASIC_INFO, (thread_info_t)&basic, &nb) == KERN_SUCCESS &&
		    basic.user_time.seconds >= 0 && basic.system_time.seconds >= 0) {
			cpu = ((uint64_t)basic.user_time.seconds + (uint64_t)basic.system_time.seconds) * 1000000ull +
			    (uint64_t)basic.user_time.microseconds + (uint64_t)basic.system_time.microseconds;
		}
		mach_port_deallocate(mach_task_self(), self);
	}
	return cpu;
}

static void
p1607_addr_sym(char *buf, size_t n, uintptr_t addr)
{
	Dl_info info = { 0 };

	if (addr != 0 && dladdr((void *)addr, &info) != 0 && info.dli_fname != NULL && info.dli_fbase != NULL) {
		const char *base = strrchr(info.dli_fname, '/');
		snprintf(buf, n, "%s+0x%llx", base ? base + 1 : info.dli_fname,
		    (unsigned long long)(addr - (uintptr_t)info.dli_fbase));
	} else {
		snprintf(buf, n, "0x%llx", (unsigned long long)addr);
	}
}

/* Non-suspending top-3 thread PC/LR snapshot inside mediaserverd, once per 5 s while decoding. */
static void
p1607_media_pc_sample(unsigned mfc_id)
{
	thread_act_array_t threads = NULL;
	mach_msg_type_number_t count = 0;
	thread_t self = mach_thread_self();

	if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
		if (self != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), self);
		return;
	}
	struct { thread_t port; integer_t usage; } top[3] = { { 0, 0 }, { 0, 0 }, { 0, 0 } };
	if (count <= 128) {
		for (mach_msg_type_number_t i = 0; i < count; i++) {
			if (threads[i] == self) continue;
			thread_basic_info_data_t info;
			mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
			if (thread_info(threads[i], THREAD_BASIC_INFO, (thread_info_t)&info, &n) != KERN_SUCCESS ||
			    (info.flags & TH_FLAGS_IDLE) || info.cpu_usage <= 0) {
				continue;
			}
			for (unsigned k = 0; k < 3; k++) {
				if (info.cpu_usage > top[k].usage) {
					for (unsigned l = 2; l > k; l--) top[l] = top[l - 1];
					top[k].port = threads[i];
					top[k].usage = info.cpu_usage;
					break;
				}
			}
		}
		char line[640];
		int pos = snprintf(line, sizeof(line), "p1607-media-pc: id=%u thr=%u", mfc_id, (unsigned)count);
		unsigned emitted = 0;
		for (unsigned k = 0; k < 3 && top[k].port != MACH_PORT_NULL; k++) {
			arm_thread_state64_t st;
			mach_msg_type_number_t ns = ARM_THREAD_STATE64_COUNT;
			thread_identifier_info_data_t ident;
			mach_msg_type_number_t ni = THREAD_IDENTIFIER_INFO_COUNT;
			if (thread_info(top[k].port, THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &ni) != KERN_SUCCESS ||
			    thread_get_state(top[k].port, ARM_THREAD_STATE64, (thread_state_t)&st, &ns) != KERN_SUCCESS) {
				continue;
			}
			char pc[96], lr[96];
			p1607_addr_sym(pc, sizeof(pc), (uintptr_t)arm_thread_state64_get_pc(st));
			p1607_addr_sym(lr, sizeof(lr), (uintptr_t)arm_thread_state64_get_lr(st));
			if (pos > 0 && (size_t)pos < sizeof(line) - 4) {
				pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " t%u=%llu:%d:%s/%s",
				    emitted, (unsigned long long)ident.thread_id, (int)top[k].usage, pc, lr);
				emitted++;
			}
		}
		if (emitted > 0 && pos > 0) {
			if ((size_t)pos >= sizeof(line) - 1) pos = (int)sizeof(line) - 2;
			line[pos++] = '\n';
			write(2, line, (size_t)pos);
		}
		/* P1609-v1: non-suspending active (non-sleeping) PC/LR scan of mediaserverd threads. */
		char aline[640];
		int apos = snprintf(aline, sizeof(aline), "p1609-media-act: id=%u thr=%u", mfc_id, (unsigned)count);
		unsigned aemit = 0;
		for (mach_msg_type_number_t i = 0; i < count && aemit < 4u; i++) {
			if (threads[i] == self) continue;
			thread_basic_info_data_t info;
			mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
			if (thread_info(threads[i], THREAD_BASIC_INFO, (thread_info_t)&info, &n) != KERN_SUCCESS ||
			    (info.flags & TH_FLAGS_IDLE) || (info.run_state != TH_STATE_RUNNING && info.cpu_usage <= 0)) {
				continue;
			}
			arm_thread_state64_t st;
			mach_msg_type_number_t ns = ARM_THREAD_STATE64_COUNT;
			thread_identifier_info_data_t ident;
			mach_msg_type_number_t ni = THREAD_IDENTIFIER_INFO_COUNT;
			if (thread_info(threads[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &ni) != KERN_SUCCESS ||
			    thread_get_state(threads[i], ARM_THREAD_STATE64, (thread_state_t)&st, &ns) != KERN_SUCCESS) {
				continue;
			}
			char pc[96], lr[96];
			p1607_addr_sym(pc, sizeof(pc), (uintptr_t)arm_thread_state64_get_pc(st));
			if (!s9_p1609_is_active_pc_sample((int)info.run_state, pc)) {
				continue;
			}
			p1607_addr_sym(lr, sizeof(lr), (uintptr_t)arm_thread_state64_get_lr(st));
			if (apos > 0 && (size_t)apos < sizeof(aline) - 4) {
				apos += snprintf(aline + apos, sizeof(aline) - (size_t)apos, " a%u=%llu:r%d:u%d:%s/%s",
				    aemit, (unsigned long long)ident.thread_id, (int)info.run_state, (int)info.cpu_usage, pc, lr);
				aemit++;
			}
		}
		if (aemit > 0 && apos > 0) {
			if ((size_t)apos >= sizeof(aline) - 1) apos = (int)sizeof(aline) - 2;
			aline[apos++] = '\n';
			write(2, aline, (size_t)apos);
		}
	}
	for (mach_msg_type_number_t i = 0; i < count; i++) {
		mach_port_deallocate(mach_task_self(), threads[i]);
	}
	if (threads != NULL) {
		vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(thread_t));
	}
	if (self != MACH_PORT_NULL) {
		mach_port_deallocate(mach_task_self(), self);
	}
}

static struct mfc_decoder *
storage(void *decoder)
{
	return CMBaseObjectGetDerivedStorage_(VTVideoDecoderGetCMBaseObject_(decoder));
}

static void
append(uint8_t **to, size_t *at, size_t *room, const uint8_t *from, size_t bytes)
{
	static const uint8_t start[4] = { 0, 0, 0, 1 };

	if (*at + bytes + 4 > *room) {
		*room = (*at + bytes + 4) * 2;
		*to = reallocf(*to, *room);
		if (*to == NULL) {
			return;
		}
	}
	memcpy(*to + *at, start, 4);
	memcpy(*to + *at + 4, from, bytes);
	*at += bytes + 4;
}

/*
 * What the block's NV12 buffers cannot hold: more than 8 bits, or other than 4:2:0. HEVC says so in its hvcC (ISO 14496-15: byte 16 the chroma
 * format, 17 and 18 the depths less 8); H.264 by the profile in its first SPS (High and below are 8-bit 4:2:0).
 */
static bool
is_8bit_420(struct mfc_decoder *d, CMVideoFormatDescriptionRef format)
{
	if (d->codec == HAKIOS_MFC_H264) {
		const uint8_t *sps = NULL;
		size_t bytes = 0;

		if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, &sps, &bytes, NULL, NULL) != noErr || bytes < 2) {
			return false;
		}
		return sps[1] == 66 || sps[1] == 77 || sps[1] == 88 || sps[1] == 100;
	}
	CFDictionaryRef atoms = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
	CFDataRef hvcc = atoms != NULL && CFGetTypeID(atoms) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(atoms, CFSTR("hvcC")) : NULL;

	if (hvcc == NULL || CFGetTypeID(hvcc) != CFDataGetTypeID() || CFDataGetLength(hvcc) < 19) {
		return false;   /* (not seen: nobody says what it is, so software) */
	}
	const uint8_t *c = CFDataGetBytePtr(hvcc);

	return (c[16] & 3) == 1 && (c[17] & 7) == 0 && (c[18] & 7) == 0;
}

static void
slots_free(struct mfc_decoder *d, uint32_t keep_mask)
{
	for (unsigned i = 0; i < 32; i++) {
		if (d->slots[i] != NULL && !(keep_mask & (1u << i))) {
			CVPixelBufferRelease(d->slots[i]);
			d->slots[i] = NULL;
		}
	}
}

static bool
open_block(struct mfc_decoder *d)
{
	struct hakios_mfc_open request;

	slots_free(d, 0);

	memset(&request, 0, sizeof(request));
	request.codec = d->codec;
	request.header = (uint64_t)(uintptr_t)d->header;
	request.header_bytes = (uint32_t)d->header_bytes;
	request.flags = d->zc ? HAKIOS_MFC_ZERO_COPY : 0;
	if (ioctl(d->fd, HAKIOS_MFC_OPEN, &request) != 0) {
		return false;
	}
	d->zc = (request.flags & HAKIOS_MFC_ZERO_COPY) != 0;
	d->zc_stride = request.stride;
	d->zc_rows = request.rows;
	if (request.width > d->width || request.height > d->height) {
		say("hakios: mfc: the stream is %ux%u, its format says %ux%u: software\n", request.width, request.height, d->width, d->height);
		return false;
	}
	d->opened = true;
	d->drained = false;
	return true;
}

static OSStatus
start_session(void *decoder, void *session, CMVideoFormatDescriptionRef format)
{
	struct mfc_decoder *d = storage(decoder);
	OSStatus (*get)(CMFormatDescriptionRef, size_t, const uint8_t **, size_t *, size_t *, int *) =
	    d->codec == HAKIOS_MFC_H264 ? CMVideoFormatDescriptionGetH264ParameterSetAtIndex : CMVideoFormatDescriptionGetHEVCParameterSetAtIndex;
	size_t count = 0, room = 0;
	const uint8_t *set;
	size_t bytes;

	d->session = session;
    __atomic_add_fetch(&d->p1574_started,1,__ATOMIC_RELAXED);
    say("p1573-vt-mfc: id=%u event=start codec=%u scope=hardware_candidate\n",d->p1573_id,d->codec);
	if (get(format, 0, NULL, NULL, &count, &d->length_size) != noErr || count == 0 || d->length_size < 1 || d->length_size > 4) {
		say("hakios: mfc: no parameter sets in the format: not for the hardware\n");
        say("p1573-vt-mfc: id=%u event=refused reason=parameter_sets\n",d->p1573_id);
		return ERR_COULD_NOT_FIND;
	}
	if (!is_8bit_420(d, format)) {
		say("hakios: mfc: more than 8 bits, or not 4:2:0: software\n");
        say("p1573-vt-mfc: id=%u event=refused reason=format\n",d->p1573_id);
		return ERR_COULD_NOT_FIND;
	}
	for (size_t i = 0; i < count; i++) {
		if (get(format, i, &set, &bytes, NULL, NULL) == noErr) {
			append(&d->header, &d->header_bytes, &room, set, bytes);
		}
	}
	CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);

	d->width = size.width;
	d->height = size.height;
	d->zc = true;                   /* (if the kernel has mfc_zc=1; it says) */
	/* the block is asked now, not at the first frame: a session refused here goes on to the software decoder (too large a stream: no memory) */
	if (!open_block(d)) {
		say("hakios: mfc: the block refuses a %dx%d stream: software\n", size.width, size.height);
        say("p1573-vt-mfc: id=%u event=refused reason=block\n",d->p1573_id);
		return ERR_COULD_NOT_FIND;
	}
	CFBooleanRef full = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
	int32_t pixel = (full != NULL && CFBooleanGetValue(full)) ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	int32_t width = size.width, height = size.height;

#define KEEP(to, key) do { CFTypeRef v = CMFormatDescriptionGetExtension(format, key); d->to = v != NULL ? CFRetain(v) : NULL; } while (0)
	KEEP(matrix, kCMFormatDescriptionExtension_YCbCrMatrix);
	KEEP(primaries, kCMFormatDescriptionExtension_ColorPrimaries);
	KEEP(transfer, kCMFormatDescriptionExtension_TransferFunction);
#undef KEEP
	CFNumberRef pixel_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &pixel), width_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &width),
	    height_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &height);
	/* zero copy: the pool's surfaces are made of the block's memory (MiniIOSurface.cpp), in the shape its firmware wants */
	int32_t one = 1, align_row = 16, align_plane = 256, extra = (int32_t)d->zc_rows - height;
	CFNumberRef one_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &one), align_row_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &align_row),
	    align_plane_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &align_plane), extra_n = CFNumberCreate(NULL, kCFNumberSInt32Type, &extra);
	const void *surface_keys[] = { CFSTR("HakiosMFCFrame") };
	const void *surface_values[] = { one_n };
	CFDictionaryRef surface = CFDictionaryCreate(NULL, surface_keys, surface_values, d->zc ? 1 : 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const void *keys[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey,
	    kCVPixelBufferBytesPerRowAlignmentKey, kCVPixelBufferPlaneAlignmentKey, kCVPixelBufferExtendedPixelsBottomKey };
	const void *values[] = { pixel_n, width_n, height_n, surface, align_row_n, align_plane_n, extra_n };
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, d->zc && extra >= 0 ? 7 : 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	OSStatus status = VTDecoderSessionSetPixelBufferAttributes_(session, attributes);
	CFRelease(attributes);
	CFRelease(surface);
	CFRelease(one_n);
	CFRelease(align_row_n);
	CFRelease(align_plane_n);
	CFRelease(extra_n);
	CFRelease(pixel_n);
	CFRelease(width_n);
	CFRelease(height_n);
    say("p1573-vt-mfc: id=%u event=configured w=%d h=%d status=%d scope=hardware_candidate_not_frame\n",d->p1573_id,width,height,(int)status);
	say("hakios: mfc: a %s session of %dx%d, %zu parameter sets (%d)\n", d->codec == HAKIOS_MFC_H264 ? "H.264" : "HEVC", width, height, count, (int)status);
	return status;
}

/* whatever frame the kernel wrote goes back to VideoToolbox: its frameRefCon by its tag */
static void
emit(struct mfc_decoder *d, uint32_t tag, CVPixelBufferRef image)
{
	uint32_t i = tag % PENDING_MAX;

	if (d->pending_set[i]) {
		d->pending_set[i] = false;
		if (image != NULL) {
			if (d->matrix != NULL) {
				CVBufferSetAttachment(image, kCVImageBufferYCbCrMatrixKey, d->matrix, kCVAttachmentMode_ShouldPropagate);
			}
			if (d->primaries != NULL) {
				CVBufferSetAttachment(image, kCVImageBufferColorPrimariesKey, d->primaries, kCVAttachmentMode_ShouldPropagate);
			}
			if (d->transfer != NULL) {
				CVBufferSetAttachment(image, kCVImageBufferTransferFunctionKey, d->transfer, kCVAttachmentMode_ShouldPropagate);
			}
		}
        unsigned frames73=image?__atomic_add_fetch(&d->p1573_frames,1,__ATOMIC_RELAXED):__atomic_add_fetch(&d->p1573_drops,1,__ATOMIC_RELAXED);
        if(frames73==1 || frames73%64==0)say("p1573-vt-mfc: id=%u event=%s count=%u scope=hardware_emit_path\n",d->p1573_id,image?"frame":"drop",frames73);
        if(image)d->p1607.emits++;else d->p1607.drops++;
		uint64_t emit_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		uint64_t emit_c0 = p1607_self_cpu_us();
		VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[i], noErr, image != NULL ? 0 : 2 /* kVTDecodeInfo_FrameDropped */, image);
		uint64_t emit_t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		uint64_t emit_c1 = p1607_self_cpu_us();
		d->p1607.emit_wall_ns += emit_t1 - emit_t0;
		if (emit_c1 >= emit_c0) {
			d->p1607.emit_cpu_us += emit_c1 - emit_c0;
		}
		/*
		 * The frame crosses to the client's process after this returns, and until the client has it nothing says it is in use: released now, the pool gives it out again and the
		 * next frame overwrites it. (Seen on the phone, mfc_vt at full speed: frame 0 with frame 1's picture, and one frame of the burst at a drain.) So the last few stay held.
		 */
		if (image != NULL) {
			CVPixelBufferRetain(image);
			if (d->recent[d->recent_at] != NULL) {
				CVPixelBufferRelease(d->recent[d->recent_at]);
			}
			d->recent[d->recent_at] = image;
			d->recent_at = (d->recent_at + 1) % RECENT_FRAMES;
		}
	}
}

static OSStatus
decode_unit(struct mfc_decoder *d, const uint8_t *stream, size_t bytes, uint32_t tag, bool *finished)
{
	struct hakios_mfc_decode request;
	OSStatus status = noErr;
	CVPixelBufferRef image = d->spare;

	d->spare = NULL;
	if (image == NULL) {
		CVPixelBufferPoolRef pool = VTDecoderSessionGetPixelBufferPool_(d->session);

		if (pool == NULL || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &image) != kCVReturnSuccess || image == NULL) {
			return ERR_MALFUNCTION;
		}
	}
	memset(&request, 0, sizeof(request));
	request.stream = (uint64_t)(uintptr_t)stream;
	request.bytes = (uint32_t)bytes;
	request.tag = tag;
	if (d->zc) {
		IOSurfaceRef surface = CVPixelBufferGetIOSurface(image);

		d->p1607.zc_calls++;
		request.surface = surface != NULL ? IOSurfaceGetID(surface) : 0;
		uint64_t io_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		uint64_t io_c0 = p1607_self_cpu_us();
		int io_rc = ioctl(d->fd, HAKIOS_MFC_DECODE, &request);
		int io_err = io_rc != 0 ? errno : 0;
		uint64_t io_t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		uint64_t io_c1 = p1607_self_cpu_us();
		d->p1607.ioctl_wall_ns += io_t1 - io_t0;
		if (io_c1 >= io_c0) {
			d->p1607.ioctl_cpu_us += io_c1 - io_c0;
		}
		if (io_rc != 0) {
			int why = io_err;

			d->spare = image;
			if (why == ENXIO && !d->first_done) {
				/* the pool's surfaces are not what was asked for (VideoToolbox made them for its client, say): copies after all */
				say("hakios: mfc: surfaces of the block's memory are not to be had: copying\n");
				CVPixelBufferRelease(d->spare);
				d->spare = NULL;
				d->zc = false;
				return open_block(d) ? decode_unit(d, stream, bytes, tag, finished) : ERR_MALFUNCTION;
			}
			if (why != EBADMSG) {
				say("hakios: mfc: a decode fails: %d\n", why);
			}
			return why == EBADMSG ? ERR_BAD_DATA : ERR_MALFUNCTION;
		}
		d->first_done = true;
		/*
		 * The block writes the frame itself, by DMA: no lock of the pixel buffer has raised the surface's seed, as
		 * the copy path's CVPixelBufferLockBaseAddress does, so whoever caches the pixels (eagl's textures, a shadow
		 * of the frame) would go on showing the frame the surface held before -- the picture stands still. A write
		 * lock raises it; taken after the ioctl, when the frame is in memory.
		 */
		if (surface != NULL && !request.finished) {
			uint64_t lk_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
			IOSurfaceLock(surface, 0, NULL);
			IOSurfaceUnlock(surface, 0, NULL);
			d->p1607.lock_wall_ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - lk_t0;
		}
		if (finished != NULL) {
			*finished = request.finished != 0;
		}
		if (request.slot >= 0 && request.slot < 32) {
			if (d->slots[request.slot] != NULL) {
				CVPixelBufferRelease(d->slots[request.slot]);
			}
			d->slots[request.slot] = image;
		} else {
			d->spare = image;
		}
		if (request.shown && request.shown_slot >= 0 && request.shown_slot < 32 && d->slots[request.shown_slot] != NULL) {
			emit(d, request.shown_tag, d->slots[request.shown_slot]);
		}
		slots_free(d, request.used);
		return noErr;
	}
	uint64_t lk_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	CVPixelBufferLockBaseAddress(image, 0);
	request.y = (uint64_t)(uintptr_t)CVPixelBufferGetBaseAddressOfPlane(image, 0);
	request.uv = (uint64_t)(uintptr_t)CVPixelBufferGetBaseAddressOfPlane(image, 1);
	request.y_stride = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(image, 0);
	request.uv_stride = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(image, 1);
	request.room_width = (uint32_t)CVPixelBufferGetWidth(image);
	request.room_height = (uint32_t)CVPixelBufferGetHeight(image);
	uint64_t io_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	d->p1607.lock_wall_ns += io_t0 - lk_t0;
	uint64_t io_c0 = p1607_self_cpu_us();
	int io_rc = ioctl(d->fd, HAKIOS_MFC_DECODE, &request);
	int io_err = io_rc != 0 ? errno : 0;
	uint64_t io_t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	uint64_t io_c1 = p1607_self_cpu_us();
	d->p1607.ioctl_wall_ns += io_t1 - io_t0;
	if (io_c1 >= io_c0) {
		d->p1607.ioctl_cpu_us += io_c1 - io_c0;
	}
	if (io_rc != 0) {
		/* EBADMSG: this frame's data; the rest (the block has died, the stream outgrew its buffers): the session cannot go on, and VideoToolbox's client makes a new one, in software if need be */
		status = io_err == EBADMSG ? ERR_BAD_DATA : ERR_MALFUNCTION;
		if (status == ERR_MALFUNCTION) {
			say("hakios: mfc: a decode fails: %d\n", io_err);
		}
	}
	uint64_t ul_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	CVPixelBufferUnlockBaseAddress(image, 0);
	d->p1607.lock_wall_ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - ul_t0;
	if (finished != NULL) {
		*finished = request.finished != 0;
	}
	if (status == noErr && request.shown) {
		uint32_t cw = request.width != 0 ? request.width : d->width;
		uint32_t ch = request.height != 0 ? request.height : d->height;
		d->p1607.copy_frames++;
		d->p1607.last_w = cw;
		d->p1607.last_h = ch;
		d->p1607.last_ystr = request.y_stride;
		d->p1607.last_uvstr = request.uv_stride;
		d->p1607.copy_rows += (uint64_t)ch + (uint64_t)(ch / 2u);
		d->p1607.copy_bytes += (uint64_t)cw * (uint64_t)ch + (uint64_t)cw * (uint64_t)(ch / 2u);
		emit(d, request.shown_tag, image);
		CVPixelBufferRelease(image);
	} else {
		d->spare = image;       /* nothing written into it: the next frame's */
	}
	return status;
}

static OSStatus
decode_frame(void *decoder, void *frame, CMSampleBufferRef sample, uint32_t flags, uint32_t *info)
{
	struct mfc_decoder *d = storage(decoder);
	uint64_t df_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	uint64_t cpu_t0 = 0, tid_now = p1607_self_tid_and_cpu_us(&cpu_t0);
	if (d->p1607.win_start_ns == 0) {
		d->p1607.win_start_ns = df_t0;
		d->p1607.win_tid = tid_now;
	} else if (tid_now != 0 && tid_now != d->p1607.win_tid) {
		d->p1607.tid_changes++;
		d->p1607.win_tid = tid_now;
	}
	d->p1607.calls++;
    unsigned inputs73=__atomic_add_fetch(&d->p1573_inputs,1,__ATOMIC_RELAXED);
    if(inputs73==1 || inputs73%64==0)say("p1573-vt-mfc: id=%u event=input count=%u\n",d->p1573_id,inputs73);
	CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
	size_t total = block != NULL ? CMBlockBufferGetDataLength(block) : 0, at = 0, out = 0, room = d->stream_bytes;
	d->p1607.in_bytes += total;
	uint8_t *source = malloc(total + 1);
	OSStatus status;

	(void)flags;
	if (info != NULL) {
		*info = 1;              /* kVTDecodeInfo_Asynchronous: a frame may come after this returns */
	}
	if (source == NULL || CMBlockBufferCopyDataBytes(block, 0, total, source) != kCMBlockBufferNoErr) {
		free(source);
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_BAD_DATA, 0, NULL);
		return noErr;
	}
	while (at + (size_t)d->length_size <= total) {
		size_t unit = 0;

		for (int i = 0; i < d->length_size; i++) {
			unit = (unit << 8) | source[at + (size_t)i];
		}
		at += (size_t)d->length_size;
		if (unit > total - at) {
			break;
		}
		append(&d->stream, &out, &room, source + at, unit);
		at += unit;
	}
	d->stream_bytes = room;
	free(source);
	uint64_t nal_t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	uint64_t nal_c1 = p1607_self_cpu_us();
	d->p1607.nal_wall_ns += nal_t1 - df_t0;
	if (nal_c1 >= cpu_t0) {
		d->p1607.nal_cpu_us += nal_c1 - cpu_t0;
	}
	if (d->stream == NULL) {
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_MALFUNCTION, 0, NULL);
		return noErr;
	}
	if (d->drained) {
		/*
		 * After FinishDelayedFrames (a seek, the end of a loop) the firmware's instance has finished: a new one starts at a key frame. What comes before
		 * that one has lost its references, and is dropped.
		 */
		CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
		CFDictionaryRef first = attachments != NULL && CFArrayGetCount(attachments) > 0 ? CFArrayGetValueAtIndex(attachments, 0) : NULL;
		CFBooleanRef not_sync = first != NULL ? CFDictionaryGetValue(first, kCMSampleAttachmentKey_NotSync) : NULL;

		if (not_sync != NULL && CFBooleanGetValue(not_sync)) {
			VTDecoderSessionEmitDecodedFrame_(d->session, frame, noErr, 2 /* kVTDecodeInfo_FrameDropped */, NULL);
			return noErr;
		}
		if (!open_block(d)) {
			say("hakios: mfc: the block would not open again after a drain\n");
			VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_MALFUNCTION, 0, NULL);
			return noErr;
		}
	}
	uint32_t tag = d->next_tag++ & 0x7FFFFFFF;

	if (d->pending_set[tag % PENDING_MAX]) {
		/* the kernel shows every frame within its few buffers: this cannot be, but VideoToolbox must hear about each */
		VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[tag % PENDING_MAX], ERR_BAD_DATA, 0, NULL);
	}
	d->pending[tag % PENDING_MAX] = frame;
	d->pending_set[tag % PENDING_MAX] = true;
	status = decode_unit(d, d->stream, out, tag, NULL);
	if (status == ERR_MALFUNCTION) {
		uint32_t i = tag % PENDING_MAX;

		d->pending_set[i] = false;
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_MALFUNCTION, 0, NULL);
	} else if (status != noErr) {
		emit(d, tag, NULL);     /* (emits with no image and the dropped flag) */
	}
	uint64_t df_t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	uint64_t cpu_t1 = 0;
	(void)p1607_self_tid_and_cpu_us(&cpu_t1);
	d->p1607.wall_ns += df_t1 - df_t0;
	if (cpu_t1 >= cpu_t0) {
		d->p1607.cpu_us += cpu_t1 - cpu_t0;
	}
	if (df_t1 - d->p1607.win_start_ns >= 5000000000ull) {
		uint64_t span_ms = (df_t1 - d->p1607.win_start_ns) / 1000000ull;
		uint64_t io_w_us = d->p1607.ioctl_wall_ns / 1000ull;
		uint64_t io_wait_us = io_w_us > d->p1607.ioctl_cpu_us ? (io_w_us - d->p1607.ioctl_cpu_us) : 0ull;
		say("p1607-mfc: id=%u tid=%llu tid_chg=%u span_ms=%llu calls=%u emits=%u drops=%u zc=%u cp_frm=%u cp_rows=%llu cp_kb=%llu geom=%ux%u:%u/%u in_kb=%llu wall_us=%llu nal_w=%llu io_w=%llu io_wait=%llu lk_w=%llu em_w=%llu cpu_us=%llu nal_c=%llu io_c=%llu em_c=%llu\n",
		    d->p1573_id, (unsigned long long)d->p1607.win_tid, d->p1607.tid_changes,
		    (unsigned long long)span_ms, d->p1607.calls, d->p1607.emits, d->p1607.drops,
		    d->p1607.zc_calls, d->p1607.copy_frames, (unsigned long long)d->p1607.copy_rows,
		    (unsigned long long)(d->p1607.copy_bytes >> 10),
		    d->p1607.last_w, d->p1607.last_h, d->p1607.last_ystr, d->p1607.last_uvstr,
		    (unsigned long long)(d->p1607.in_bytes >> 10),
		    (unsigned long long)(d->p1607.wall_ns / 1000ull), (unsigned long long)(d->p1607.nal_wall_ns / 1000ull),
		    (unsigned long long)io_w_us, (unsigned long long)io_wait_us,
		    (unsigned long long)(d->p1607.lock_wall_ns / 1000ull), (unsigned long long)(d->p1607.emit_wall_ns / 1000ull),
		    (unsigned long long)d->p1607.cpu_us, (unsigned long long)d->p1607.nal_cpu_us,
		    (unsigned long long)d->p1607.ioctl_cpu_us, (unsigned long long)d->p1607.emit_cpu_us);
		p1607_media_pc_sample(d->p1573_id);
		memset(&d->p1607, 0, sizeof(d->p1607));
		d->p1607.win_start_ns = df_t1;
		d->p1607.win_tid = tid_now;
	}
	return noErr;
}

static OSStatus
finish_delayed(void *decoder)
{
	struct mfc_decoder *d = storage(decoder);
	bool finished = false;

	for (int i = 0; d->opened && !finished && i < PENDING_MAX; i++) {
		if (decode_unit(d, NULL, 0, 0, &finished) != noErr) {
			break;
		}
	}
	d->drained = d->opened;
	slots_free(d, 0);
	/* what the block never showed comes back as dropped */
	for (int i = 0; i < PENDING_MAX; i++) {
		if (d->pending_set[i]) {
			d->pending_set[i] = false;
			VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[i], noErr, 2 /* kVTDecodeInfo_FrameDropped */, NULL);
		}
	}
	return noErr;
}

static Boolean
can_accept(void *decoder, CMFormatDescriptionRef format)
{
    struct mfc_decoder *d=storage(decoder);(void)format;
    unsigned n=__atomic_add_fetch(&d->p1574_accept,1,__ATOMIC_RELAXED);
    if(n==1 || n%64==0)say("p1574-vt-mfc: id=%u event=can_accept count=%u answer=0 scope=existing_policy\n",d->p1573_id,n);
	return false;           /* a new format is a new session (the block's instance is sized for one stream) */
}

static OSStatus
copy_supported(void *decoder, CFDictionaryRef *out)
{
    struct mfc_decoder *d=storage(decoder);
    unsigned n=__atomic_add_fetch(&d->p1574_supported,1,__ATOMIC_RELAXED);
    if(n==1 || n%64==0)say("p1574-vt-mfc: id=%u event=copy_supported count=%u scope=capability_probe\n",d->p1573_id,n);
	*out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	return noErr;
}

static void
finalize(void *object)
{
	struct mfc_decoder *d = CMBaseObjectGetDerivedStorage_(object);
    uint64_t elapsed74=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-d->p1574_created_ns;
    say("p1574-vt-mfc: id=%u event=lifetime us=%llu started=%u supported=%u accept=%u scope=candidate_not_selection\n",
        d->p1573_id,(unsigned long long)(elapsed74/1000),__atomic_load_n(&d->p1574_started,__ATOMIC_RELAXED),
        __atomic_load_n(&d->p1574_supported,__ATOMIC_RELAXED),__atomic_load_n(&d->p1574_accept,__ATOMIC_RELAXED));
    say("p1573-vt-mfc: id=%u event=finalize inputs=%u frames=%u drops=%u scope=hardware_emit_path\n",d->p1573_id,
        __atomic_load_n(&d->p1573_inputs,__ATOMIC_RELAXED),__atomic_load_n(&d->p1573_frames,__ATOMIC_RELAXED),__atomic_load_n(&d->p1573_drops,__ATOMIC_RELAXED));

	if (d->fd >= 0) {
		close(d->fd);   /* the kernel closes the instance */
	}
	for (unsigned i = 0; i < RECENT_FRAMES; i++) {
		if (d->recent[i] != NULL) {
			CVPixelBufferRelease(d->recent[i]);
		}
	}
	slots_free(d, 0);
	free(d->header);
	free(d->stream);
	if (d->matrix != NULL) {
		CFRelease(d->matrix);
	}
	if (d->primaries != NULL) {
		CFRelease(d->primaries);
	}
	if (d->transfer != NULL) {
		CFRelease(d->transfer);
	}
	if (d->spare != NULL) {
		CVPixelBufferRelease(d->spare);
	}
}

static const struct {
	uint64_t version;
	size_t storage;
	void *equal, *invalidate;
	void (*finalize)(void *);
	void *copy_description, *copy_property, *set_property, *barrier, *protocol;
} base_class = { 1, sizeof(struct mfc_decoder), NULL, NULL, finalize, NULL, NULL, NULL, NULL, NULL };

static const struct {
	uint64_t version;
	OSStatus (*start)(void *, void *, CMVideoFormatDescriptionRef);
	OSStatus (*decode)(void *, void *, CMSampleBufferRef, uint32_t, uint32_t *);
	OSStatus (*copy_supported)(void *, CFDictionaryRef *);
	void *set_properties, *copy_serializable;
	Boolean (*can_accept)(void *, CMFormatDescriptionRef);
	OSStatus (*finish)(void *);
	void *later[4];
} decoder_class = { 3, start_session, decode_frame, copy_supported, NULL, NULL, can_accept, finish_delayed, { NULL, NULL, NULL, NULL } };

static const struct { void *zero; const void *base, *derived; } vtable = { NULL, &base_class, &decoder_class };

static OSStatus
create(uint32_t codec, CFAllocatorRef allocator, void **out)
{
    uint64_t began74=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	int fd = open("/dev/hakios-mfc", O_RDWR);
    int saved74=errno;
    uint64_t open74=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    errno=saved74;
	void *object = NULL;
	OSStatus status;

    unsigned id73=__atomic_add_fetch(&p1573_create_count,1,__ATOMIC_RELAXED);
	if (fd < 0) {
        unsigned refused73=__atomic_add_fetch(&p1573_refused_count,1,__ATOMIC_RELAXED);
        if(refused73<=16 || refused73%64==0)say("p1573-vt-mfc: id=%u event=refused codec=%08x reason=open errno=%d refused=%u scope=fallback_possible_not_selected\n",id73,codec,errno,refused73);
		return ERR_COULD_NOT_FIND;      /* VideoToolbox goes on to the software decoder */
	}
	status = CMDerivedObjectCreate_(allocator, &vtable, VTVideoDecoderGetClassID_(), &object);
	if (status != noErr) {
		close(fd);
		return status;
	}
	struct mfc_decoder *d = CMBaseObjectGetDerivedStorage_(object);

	memset(d, 0, sizeof(*d));
	d->fd = fd;
    d->p1573_id=id73;d->p1574_created_ns=began74;
    say("p1574-vt-mfc: id=%u event=create_timing open_us=%llu object_us=%llu scope=hardware_candidate\n",
        id73,(unsigned long long)((open74-began74)/1000),(unsigned long long)((clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-open74)/1000));
    say("p1573-vt-mfc: id=%u event=create codec=%08x scope=hardware_candidate\n",id73,codec);
	d->codec = codec == 'avc1' ? HAKIOS_MFC_H264 : HAKIOS_MFC_HEVC;
	*out = object;
	return noErr;
}

void
hakios_mfc_decoder_register(void)
{
	static const struct { uint32_t codec; CFStringRef id, name; } codecs[] = {
		{ 'avc1', CFSTR("com.apple.videotoolbox.videodecoder.avc.hakios.mfc"), CFSTR("H.264 (Exynos MFC)") },
		{ 'hvc1', CFSTR("com.apple.videotoolbox.videodecoder.hevc.hakios.mfc"), CFSTR("HEVC (Exynos MFC)") },
	};
	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW | RTLD_GLOBAL);

	if (access("/dev/hakios-mfc", F_OK) != 0 || vt == NULL || cm == NULL) {
		return;
	}
#define LOOK(from, name) (name##_ = dlsym(from, #name))
	if (!LOOK(vt, VTVideoDecoderGetClassID) || !LOOK(vt, VTVideoDecoderGetCMBaseObject) || !LOOK(vt, VTDecoderSessionSetPixelBufferAttributes) ||
	    !LOOK(vt, VTDecoderSessionGetPixelBufferPool) || !LOOK(vt, VTDecoderSessionEmitDecodedFrame) || !LOOK(vt, VTRegisterVideoDecoderWithInfo) ||
	    !LOOK(cm, CMDerivedObjectCreate) || !LOOK(cm, CMBaseObjectGetDerivedStorage) || !LOOK(vt, kVTVideoDecoderList_DecoderID) ||
	    !LOOK(vt, kVTVideoDecoderList_DecoderName)) {
		say("hakios: mfc: something of VideoToolbox's is not where it was: the hardware decoder is not registered\n");
		return;
	}
	for (size_t i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++) {
		const void *keys[] = { *kVTVideoDecoderList_DecoderID_, *kVTVideoDecoderList_DecoderName_ };
		const void *values[] = { codecs[i].id, codecs[i].name };
		CFDictionaryRef info = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		OSStatus status = VTRegisterVideoDecoderWithInfo_(codecs[i].codec, info, create);

		CFRelease(info);
		say("hakios: mediaserverd: the MFC's decoder registered for '%c%c%c%c' (%d)\n", (codecs[i].codec >> 24) & 0xFF,
		    (codecs[i].codec >> 16) & 0xFF, (codecs[i].codec >> 8) & 0xFF, codecs[i].codec & 0xFF, (int)status);
	}
}
