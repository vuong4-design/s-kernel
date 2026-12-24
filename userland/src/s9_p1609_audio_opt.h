#ifndef S9_P1609_AUDIO_OPT_H
#define S9_P1609_AUDIO_OPT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * P1609-v3: Audio DSP optimization & kernel-sys attribution helpers.
 *
 * Verified iOS 16.5 (20F66) libAudioDSP.dylib & AudioToolbox (MEMixerChannel.cpp):
 *  - Bypass 13 heavy iPhone X (D22) speaker protection & acoustic-modeling AUs:
 *      'spp2', 'spp3' (CLSPKernel_v5), 'atsp', 'lsmg', 'vben', 'mozs', 'rosh',
 *      'tmst', 'mstk', 'buzk', 'cfrk', 'cdly', 'nbeq'.
 *  - MUST NOT bypass volume, gain-ramp, DC-block, haptics, or mic AUs:
 *      'voli' (AUVolume), 'vrq2' (AUVariableEQV2: receives system volume dB via
 *      kAUVariableEQV2Param_PreGainDB in MEMixerChannel.cpp), 'plug' (AUEarPlug:
 *      linear Initial Level dB / Ramp Time mute-attenuator), 'dccb' (AUDCBlocker),
 *      'fxgn' (AUFixedGain), 'happ' (AUHapticsProtection), 'bem2' (AUBeam2).
 *
 * On Galaxy S9 (starlte), MAX98512 smart amps are protected in-kernel by
 * hakios.guard.c. Bypassing the 13 D22 acoustic-modeling AUs cut audio_IO CPU
 * from 13.84% -> 1.11% in CI #65, while CI #65 + binary analysis proved 'vrq2'
 * and 'plug' carry system volume attenuation with ~0% DSP CPU overhead.
 */

enum {
	P1609_AU_TYPE_EFFECT   = 0x61756678u, /* 'aufx' */
	P1609_AU_MFG_APPLE     = 0x6170706cu, /* 'appl' */
	/* P1609-v1: iPhone X (D22) closed-loop speaker protection AUs */
	P1609_AU_SUB_SPP2      = 0x73707032u, /* 'spp2' AUSpeakerProtectionV2 */
	P1609_AU_SUB_SPP3      = 0x73707033u, /* 'spp3' AUSpeakerProtectionV3 (CLSPKernel_v5) */
	P1609_AU_SUB_ATSP      = 0x61747370u, /* 'atsp' AUThermalSpeakerProtection */
	P1609_AU_SUB_LSMG      = 0x6c736d67u, /* 'lsmg' AULoudspeakerManager */
	/* P1609-v2/v3: Heavy D22 speaker acoustic-modeling AUs verified in CI #64/#65 */
	P1609_AU_SUB_VBEN      = 0x7662656eu, /* 'vben' AUVirtualBass */
	P1609_AU_SUB_MOZS      = 0x6d6f7a73u, /* 'mozs' AUMozartCompressorSingleBand */
	P1609_AU_SUB_ROSH      = 0x726f7368u, /* 'rosh' AURotationShading */
	P1609_AU_SUB_TMST      = 0x746d7374u, /* 'tmst' AUToneMeister */
	P1609_AU_SUB_MSTK      = 0x6d73746bu, /* 'mstk' AUMeisterStueck */
	P1609_AU_SUB_BUZK      = 0x62757a6bu, /* 'buzk' AUBuzzKill */
	P1609_AU_SUB_CFRK      = 0x6366726bu, /* 'cfrk' AUControlFreak */
	P1609_AU_SUB_CDLY      = 0x63646c79u, /* 'cdly' AUChannelSpecificDelay */
	P1609_AU_SUB_NBEQ      = 0x6e626571u, /* 'nbeq' AUNBandEQ */
	/* Functional / volume-control AUs that MUST remain active */
	P1609_AU_SUB_VOLI      = 0x766f6c69u, /* 'voli' AUVolume */
	P1609_AU_SUB_VRQ2      = 0x76727132u, /* 'vrq2' AUVariableEQV2 (system volume PreGain dB) */
	P1609_AU_SUB_PLUG      = 0x706c7567u, /* 'plug' AUEarPlug (linear Initial Level dB / Ramp Time) */
	P1609_AU_SUB_DCCB      = 0x64636362u, /* 'dccb' AUDCBlocker */
	P1609_AU_SUB_FXGN      = 0x6678676eu, /* 'fxgn' AUFixedGain */
	P1609_AU_SUB_HAPP      = 0x68617070u, /* 'happ' AUHapticsProtection */
	P1609_AU_SUB_BEM2      = 0x62656d32u, /* 'bem2' AUBeam2 (mic) */
	P1609_AU_PROP_BYPASS   = 21u,         /* kAudioUnitProperty_BypassEffect */
	P1609_AU_PROP_CLASS    = 0u,          /* kAudioUnitProperty_ClassInfo */
	P1609_AU_PROP_CLASSDOC = 50u,         /* kAudioUnitProperty_ClassInfoFromDocument */
	P1609_AU_SCOPE_GLOBAL  = 0u,          /* kAudioUnitScope_Global */
};

static inline bool
s9_p1609_should_bypass_speaker_au(uint32_t type, uint32_t sub_type, uint32_t mfg, bool enabled)
{
	if (!enabled) {
		return false;
	}
	if (type != P1609_AU_TYPE_EFFECT || mfg != P1609_AU_MFG_APPLE) {
		return false;
	}
	switch (sub_type) {
	case P1609_AU_SUB_SPP2:
	case P1609_AU_SUB_SPP3:
	case P1609_AU_SUB_ATSP:
	case P1609_AU_SUB_LSMG:
	case P1609_AU_SUB_VBEN:
	case P1609_AU_SUB_MOZS:
	case P1609_AU_SUB_ROSH:
	case P1609_AU_SUB_TMST:
	case P1609_AU_SUB_MSTK:
	case P1609_AU_SUB_BUZK:
	case P1609_AU_SUB_CFRK:
	case P1609_AU_SUB_CDLY:
	case P1609_AU_SUB_NBEQ:
		return true;
	default:
		return false;
	}
}

static inline void
s9_p1609_fourcc_str(uint32_t code, char out[5])
{
	for (unsigned i = 0; i < 4; i++) {
		unsigned char c = (unsigned char)((code >> (24u - 8u * i)) & 0xffu);
		out[i] = (c >= 32u && c < 127u) ? (char)c : '?';
	}
	out[4] = '\0';
}

/* Priority #2 helper: identify whether a sampled PC/run_state represents active
 * non-sleeping execution rather than a kernel wait/park stub. */
static inline bool
s9_p1609_is_active_pc_sample(int run_state, const char *pc_sym)
{
	if (run_state == 1 /* TH_STATE_RUNNING */) {
		return true;
	}
	if (pc_sym == NULL || pc_sym[0] == '\0') {
		return false;
	}
	if (strncmp(pc_sym, "libsystem_kernel.dylib+", 23) == 0) {
		const char *off = pc_sym + 23;
		if (strcmp(off, "0x183c") == 0 ||
		    strcmp(off, "0x14b0") == 0 ||
		    strcmp(off, "0x146c") == 0 ||
		    strcmp(off, "0xf84") == 0 ||
		    strcmp(off, "0x1664") == 0 ||
		    strcmp(off, "0xff0") == 0) {
			return false;
		}
	}
	return true;
}

/* Priority #2 helper: select key processes for p1609-sys: syscall/fault breakdown. */
static inline bool
s9_p1609_sys_focus(const char *proc_name)
{
	if (proc_name == NULL) {
		return false;
	}
	return strcmp(proc_name, "mediaserverd") == 0 ||
	       strcmp(proc_name, "com.apple.WebKit.GPU") == 0 ||
	       strcmp(proc_name, "com.apple.WebKit.WebContent") == 0 ||
	       strcmp(proc_name, "backboardd") == 0 ||
	       strcmp(proc_name, "MobileSafari") == 0;
}

#endif
