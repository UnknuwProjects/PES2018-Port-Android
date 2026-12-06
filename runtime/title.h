#pragma once
// The guest addresses the runtime names for PES 2018 (default.xex, Europe, title
// update 0). The runtime hooks the title's own functions by address; a hook
// whose address is not defined here is compiled out, and the generic kernel,
// GPU and audio layers run without it.
//
// Located in the decoded image (pes/default.pe) with tools/find_in_title.py.
// A function entry is the bare hex address, without 0x, so GUEST_HOOK can paste
// it onto sub_ / __imp__sub_ / 0x.

#define PES17_TITLE_NAME  "PES 2018"
#define T_ENTRY_POINT   0x824366D8u          // the XEX header's ENTRY_POINT

// ---- still to be located (see docs/PORTING.md) -----------------------------
// D3D9 (statically linked): the arena wait and the shader-object initialisers.
// Present is sub_824198E0 = D3D's swap (device, front buffer texture, params);
// the render thread's swap command (sub_83861FA0) calls it, and it ends in the
// VdSwap path. Its device offsets (present interval 13596 etc.) are MW2's and
// are NOT valid for PES: with a 60 -> 30 pacing change no device field differs.
#define T_D3D_Present          824198E0
// #define T_D3D_ArenaWait        ........

// Data the diagnostics read; zero means "not derived for this title".
#define T_DATA_DeviceTable     0u
#define T_DATA_ClientStates    0u
#define T_CLIENT_VALID         0u
#define T_CLIENT_ORIGIN        0u
#define T_CLIENT_ANGLES        0u

// Import records of the data variables the runtime fills in (kernel.cpp): the
// word at this address is the XEX import record (0x0001<ordinal>) until the
// runtime replaces it with a pointer. Found by parsing the XEX import table.
#define T_DATA_TimeStampBundlePtr  0x82000728u   // KeTimeStampBundle, ordinal 0xAD
#define T_DATA_DebugMonitorPtr     0x8200065Cu   // KeDebugMonitorData, ordinal 0x59

// D3D9's wait for the GPU to pass a fence: (device, fence, flags, ...). It spins
// until the word the device's +11024 points at -- written by the command
// processor's end-of-pipe EVENT_WRITE_SHD -- reaches the fence; +11036 is the
// last fence issued. Found from the main thread stalled in it (d3d_hooks.cpp).
#define T_D3D_BlockOnFence     824170F8

// The title's 16:9 aspect, as floats it loads (lfs) from its own data. There
// are three copies, and they do different jobs:
// - 0x821B15A4: read only by a rectangle-fit helper (sub_82FA4D40), which
//   compares the current aspect against it and against its reciprocal, the
//   0.5625 (9/16) stored right after it at 0x821B15B8.
// - 0x8236E784: one float in the character viewer's script-class data;
//   sub_83C72A68 and sub_83C72D60 pass it as the divisor of an atan-based
//   FOV conversion (sub_82AB52C0). It is not the match camera's source.
// - 0x8203F618: the camera module's own source. The display singleton's
//   GetAspect (sub_831B4F60) returns it, the camera presets (the
//   sub_8293AF88 family) store it in their objects, and the script-bound
//   camera classes for the MATCH/FIELD/BALL/RECORD/INFO/OUTPUT channels
//   multiply their view angle by it. It sits in a constants table right
//   after the 4:3 constant at 0x8203F614.
// PES17_ASPECT writes the screen's own aspect over all three, and 1/aspect
// over the reciprocal (main.cpp's Widen), so the title composes its picture
// for the screen's shape itself. The 0.5625 at 0x8203765C is not one of
// these: it is a squared-distance threshold and a field scaler in unrelated
// code, and it is never patched.
#define T_DATA_Aspect16x9      0x821B15A4u
#define T_DATA_Aspect16x9b     0x8236E784u
#define T_DATA_Aspect16x9c     0x8203F618u
#define T_DATA_Aspect9x16      0x821B15B8u

// Hooking a recompiled function by address: GUEST_HOOK(T_x) { ... GUEST_ORIG(T_x)(ctx, base); }
#define PES17_CAT_(a, b) a##b
#define PES17_CAT(a, b) PES17_CAT_(a, b)
#define PES17_STR_(x) #x
#define PES17_STR(x) PES17_STR_(x)
#define GUEST_FUNC(name) PES17_CAT(sub_, name)          // the recompiled function
#define GUEST_ORIG(name) PES17_CAT(__imp__sub_, name)   // the original, once the function is hooked
#define GUEST_ADDR(name) PES17_CAT(0x, name)            // its guest address
#define GUEST_NAME(name) "sub_" PES17_STR(name)         // its name, for a log line
#define GUEST_HOOK(name) PPC_FUNC_IMPL(GUEST_ORIG(name)); PPC_FUNC(GUEST_FUNC(name))
