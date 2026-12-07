/* COM objects for the game: guest-visible objects whose vtable slots are magic addresses routed to host methods.
   Object layout in guest memory: +0 vtable, +4 refcount, +8 host object id. Methods are stdcall, ARG(0) = this. */
#define G_COMFN 0x7ffa0000u
enum { IF_DD7, IF_DDS7, IF_D3D7, IF_D3DDEV7, IF_D3DVB7, IF_CLIP, IF_PAL, IF_GAMMA, IF_DS, IF_DSB, IF_DS3DB, IF_DS3DL, IF_DI, IF_DID, IF_DPL, IF_DP4, IF_AMMS, IF_DDMS, IF_DDSS, IF_FG, IF_MCTL, IF_MEV, IF_MPOS, IF_BAUD, IF_VWIN, IF_BVID, IF_COUNT };
static const char *IFNAME[IF_COUNT] = {"IDirectDraw7", "IDirectDrawSurface7", "IDirect3D7", "IDirect3DDevice7",
    "IDirect3DVertexBuffer7", "IDirectDrawClipper", "IDirectDrawPalette", "IDirectDrawGammaControl", "IDirectSound", "IDirectSoundBuffer",
    "IDirectSound3DBuffer", "IDirectSound3DListener", "IDirectInput7", "IDirectInputDevice7", "IDirectPlayLobby3A", "IDirectPlay4A", "IAMMultiMediaStream", "IDirectDrawMediaStream", "IDirectDrawStreamSample", "IGraphBuilder", "IMediaControl", "IMediaEventEx", "IMediaPosition", "IBasicAudio", "IVideoWindow", "IBasicVideo"};
static const char *M_DD7[] = {"QueryInterface", "AddRef", "Release", "Compact", "CreateClipper", "CreatePalette", "CreateSurface",
    "DuplicateSurface", "EnumDisplayModes", "EnumSurfaces", "FlipToGDISurface", "GetCaps", "GetDisplayMode", "GetFourCCCodes",
    "GetGDISurface", "GetMonitorFrequency", "GetScanLine", "GetVerticalBlankStatus", "Initialize", "RestoreDisplayMode",
    "SetCooperativeLevel", "SetDisplayMode", "WaitForVerticalBlank", "GetAvailableVidMem", "GetSurfaceFromDC", "RestoreAllSurfaces",
    "TestCooperativeLevel", "GetDeviceIdentifier", "StartModeTest", "EvaluateMode", 0};
static const char *M_DDS7[] = {"QueryInterface", "AddRef", "Release", "AddAttachedSurface", "AddOverlayDirtyRect", "Blt", "BltBatch",
    "BltFast", "DeleteAttachedSurface", "EnumAttachedSurfaces", "EnumOverlayZOrders", "Flip", "GetAttachedSurface", "GetBltStatus",
    "GetCaps", "GetClipper", "GetColorKey", "GetDC", "GetFlipStatus", "GetOverlayPosition", "GetPalette", "GetPixelFormat",
    "GetSurfaceDesc", "Initialize", "IsLost", "Lock", "ReleaseDC", "Restore", "SetClipper", "SetColorKey", "SetOverlayPosition",
    "SetPalette", "Unlock", "UpdateOverlay", "UpdateOverlayDisplay", "UpdateOverlayZOrder", "GetDDInterface", "PageLock", "PageUnlock",
    "SetSurfaceDesc", "SetPrivateData", "GetPrivateData", "FreePrivateData", "GetUniquenessValue", "ChangeUniquenessValue",
    "SetPriority", "GetPriority", "SetLOD", "GetLOD", 0};
static const char *M_D3D7[] = {"QueryInterface", "AddRef", "Release", "EnumDevices", "CreateDevice", "CreateVertexBuffer",
    "EnumZBufferFormats", "EvictManagedTextures", 0};
static const char *M_DEV7[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "EnumTextureFormats", "BeginScene", "EndScene",
    "GetDirect3D", "SetRenderTarget", "GetRenderTarget", "Clear", "SetTransform", "GetTransform", "SetViewport", "MultiplyTransform",
    "GetViewport", "SetMaterial", "GetMaterial", "SetLight", "GetLight", "SetRenderState", "GetRenderState", "BeginStateBlock",
    "EndStateBlock", "PreLoad", "DrawPrimitive", "DrawIndexedPrimitive", "SetClipStatus", "GetClipStatus", "DrawPrimitiveStrided",
    "DrawIndexedPrimitiveStrided", "DrawPrimitiveVB", "DrawIndexedPrimitiveVB", "ComputeSphereVisibility", "GetTexture", "SetTexture",
    "GetTextureStageState", "SetTextureStageState", "ValidateDevice", "ApplyStateBlock", "CaptureStateBlock", "DeleteStateBlock",
    "CreateStateBlock", "Load", "LightEnable", "GetLightEnable", "SetClipPlane", "GetClipPlane", "GetInfo", 0};
static const char *M_VB7[] = {"QueryInterface", "AddRef", "Release", "Lock", "Unlock", "ProcessVertices", "GetVertexBufferDesc",
    "Optimize", "ProcessVerticesStrided", 0};
static const char *M_CLIP[] = {"QueryInterface", "AddRef", "Release", "GetClipList", "GetHWnd", "Initialize", "IsClipListChanged",
    "SetClipList", "SetHWnd", 0};
static const char *M_PAL[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "GetEntries", "Initialize", "SetEntries", 0};
static const char *M_GAMMA[] = {"QueryInterface", "AddRef", "Release", "GetGammaRamp", "SetGammaRamp", 0};
static const char *M_DS[] = {"QueryInterface", "AddRef", "Release", "CreateSoundBuffer", "GetCaps", "DuplicateSoundBuffer",
    "SetCooperativeLevel", "Compact", "GetSpeakerConfig", "SetSpeakerConfig", "Initialize", 0};
static const char *M_DSB[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "GetCurrentPosition", "GetFormat", "GetVolume", "GetPan",
    "GetFrequency", "GetStatus", "Initialize", "Lock", "Play", "SetCurrentPosition", "SetFormat", "SetVolume", "SetPan", "SetFrequency",
    "Stop", "Unlock", "Restore", 0};
static const char *M_DS3DB[] = {"QueryInterface", "AddRef", "Release", "GetAllParameters", "GetConeAngles", "GetConeOrientation",
    "GetConeOutsideVolume", "GetMaxDistance", "GetMinDistance", "GetMode", "GetPosition", "GetVelocity", "SetAllParameters",
    "SetConeAngles", "SetConeOrientation", "SetConeOutsideVolume", "SetMaxDistance", "SetMinDistance", "SetMode", "SetPosition", "SetVelocity", 0};
static const char *M_DS3DL[] = {"QueryInterface", "AddRef", "Release", "GetAllParameters", "GetDistanceFactor", "GetDopplerFactor",
    "GetOrientation", "GetPosition", "GetRolloffFactor", "GetVelocity", "SetAllParameters", "SetDistanceFactor", "SetDopplerFactor",
    "SetOrientation", "SetPosition", "SetRolloffFactor", "SetVelocity", "CommitDeferredSettings", 0};
static const char *M_DI[] = {"QueryInterface", "AddRef", "Release", "CreateDevice", "EnumDevices", "GetDeviceStatus", "RunControlPanel",
    "Initialize", "FindDevice", "CreateDeviceEx", 0};
static const char *M_DID[] = {"QueryInterface", "AddRef", "Release", "GetCapabilities", "EnumObjects", "GetProperty", "SetProperty", "Acquire",
    "Unacquire", "GetDeviceState", "GetDeviceData", "SetDataFormat", "SetEventNotification", "SetCooperativeLevel", "GetObjectInfo",
    "GetDeviceInfo", "RunControlPanel", "Initialize", "CreateEffect", "EnumEffects", "GetEffectInfo", "GetForceFeedbackState",
    "SendForceFeedbackCommand", "EnumCreatedEffectObjects", "Escape", "Poll", "SendDeviceData", "EnumEffectsInFile", "WriteEffectToFile", 0};
static const char *M_DPL[] = {"QueryInterface", "AddRef", "Release", "Connect", "CreateAddress", "EnumAddress", "EnumAddressTypes",
    "EnumLocalApplications", "GetConnectionSettings", "ReceiveLobbyMessage", "RunApplication", "SendLobbyMessage", "SetConnectionSettings",
    "SetLobbyMessageEvent", "CreateCompoundAddress", "ConnectEx", "RegisterApplication", "UnregisterApplication", "WaitForConnectionSettings", 0};
static const char *M_DP4[] = {"QueryInterface", "AddRef", "Release", "AddPlayerToGroup", "Close", "CreateGroup", "CreatePlayer",
    "DeletePlayerFromGroup", "DestroyGroup", "DestroyPlayer", "EnumGroupPlayers", "EnumGroups", "EnumPlayers", "EnumSessions", "GetCaps",
    "GetGroupData", "GetGroupName", "GetMessageCount", "GetPlayerAddress", "GetPlayerCaps", "GetPlayerData", "GetPlayerName",
    "GetSessionDesc", "Initialize", "Open", "Receive", "Send", "SetGroupData", "SetGroupName", "SetPlayerData", "SetPlayerName",
    "SetSessionDesc", "AddGroupToGroup", "CreateGroupInGroup", "DeleteGroupFromGroup", "EnumConnections", "EnumGroupsInGroup",
    "GetGroupConnectionSettings", "InitializeConnection", "SecureOpen", "SendChatMessage", "SetGroupConnectionSettings", "StartSession",
    "GetGroupFlags", "GetGroupParent", "GetPlayerAccount", "GetPlayerFlags", "GetGroupOwner", "SetGroupOwner", "SendEx", "GetMessageQueue",
    "CancelMessage", "CancelPriority", 0};
static const char *M_AMMS[] = {"QueryInterface", "AddRef", "Release", "GetInformation", "GetMediaStream", "EnumMediaStreams", "GetState",
    "SetState", "GetTime", "GetDuration", "Seek", "GetEndOfStreamEventHandle", "Initialize", "GetFilterGraph", "GetFilter",
    "AddMediaStream", "OpenFile", "OpenMoniker", "Render", 0};
static const char *M_DDMS[] = {"QueryInterface", "AddRef", "Release", "GetMultiMediaStream", "GetInformation", "SetSameFormat",
    "AllocateSample", "CreateSharedSample", "SendEndOfStream", "GetFormat", "SetFormat", "GetDirectDraw", "SetDirectDraw",
    "CreateSample", "GetTimePerFrame", 0};
static const char *M_DDSS[] = {"QueryInterface", "AddRef", "Release", "GetMediaStream", "GetSampleTimes", "SetSampleTimes", "Update",
    "CompletionStatus", "GetSurface", "SetRect", 0};
static const char *M_FG[] = {"QueryInterface", "AddRef", "Release", "AddFilter", "RemoveFilter", "EnumFilters", "FindFilterByName", "ConnectDirect", "Reconnect", "Disconnect", "SetDefaultSyncSource", "Connect", "Render", "RenderFile", "AddSourceFilter", "SetLogFile", "Abort", "ShouldOperationContinue", 0};
static const char *M_MCTL[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "Run", "Pause", "Stop", "GetState", "RenderFile", "AddSourceFilter", "get_FilterCollection", "get_RegFilterCollection", "StopWhenReady", 0};
static const char *M_MEV[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "GetEventHandle", "GetEvent", "WaitForCompletion", "CancelDefaultHandling", "RestoreDefaultHandling", "FreeEventParams", "SetNotifyWindow", "SetNotifyFlags", "GetNotifyFlags", 0};
static const char *M_MPOS[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "get_Duration", "put_CurrentPosition", "get_CurrentPosition", "get_StopTime", "put_StopTime", "get_PrerollTime", "put_PrerollTime", "put_Rate", "get_Rate", "CanSeekForward", "CanSeekBackward", 0};
static const char *M_BAUD[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "put_Volume", "get_Volume", "put_Balance", "get_Balance", 0};
static const char *M_VWIN[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "put_Caption", "get_Caption", "put_WindowStyle", "get_WindowStyle", "put_WindowStyleEx", "get_WindowStyleEx", "put_AutoShow", "get_AutoShow", "put_WindowState", "get_WindowState", "put_BackgroundPalette", "get_BackgroundPalette", "put_Visible", "get_Visible", "put_Left", "get_Left", "put_Width", "get_Width", "put_Top", "get_Top", "put_Height", "get_Height", "put_Owner", "get_Owner", "put_MessageDrain", "get_MessageDrain", "get_BorderColor", "put_BorderColor", "get_FullScreenMode", "put_FullScreenMode", "SetWindowForeground", "NotifyOwnerMessage", "SetWindowPosition", "GetWindowPosition", "GetMinIdealImageSize", "GetMaxIdealImageSize", "GetRestorePosition", "HideCursor", "IsCursorHidden", 0};
static const char *M_BVID[] = {"QueryInterface", "AddRef", "Release", "GetTypeInfoCount", "GetTypeInfo", "GetIDsOfNames", "Invoke", "get_AvgTimePerFrame", "get_BitRate", "get_BitErrorRate", "get_VideoWidth", "get_VideoHeight", "put_SourceLeft", "get_SourceLeft", "put_SourceWidth", "get_SourceWidth", "put_SourceTop", "get_SourceTop", "put_SourceHeight", "get_SourceHeight", "put_DestinationLeft", "get_DestinationLeft", "put_DestinationWidth", "get_DestinationWidth", "put_DestinationTop", "get_DestinationTop", "put_DestinationHeight", "get_DestinationHeight", "SetSourcePosition", "GetSourcePosition", "SetDefaultSourcePosition", "SetDestinationPosition", "GetDestinationPosition", "SetDefaultDestinationPosition", "GetVideoSize", "GetVideoPaletteEntries", "GetCurrentImage", "IsUsingDefaultSource", "IsUsingDefaultDestination", 0};
static const char **MNAMES[IF_COUNT] = {M_DD7, M_DDS7, M_D3D7, M_DEV7, M_VB7, M_CLIP, M_PAL, M_GAMMA, M_DS, M_DSB, M_DS3DB, M_DS3DL, M_DI, M_DID, M_DPL, M_DP4, M_AMMS, M_DDMS, M_DDSS, M_FG, M_MCTL, M_MEV, M_MPOS, M_BAUD, M_VWIN, M_BVID};
static imp_fn MIMPL[IF_COUNT][64];
#include "com_counts.inc"
static uint32_t VTBL[IF_COUNT];
static uint32_t com_live[65536]; static int com_live_n;   /* c369: objects in the COM region */

enum { DP_LOCAL_OBJECT_EXTRA = 26268 };

static uint32_t com_new(int iface, uint32_t extra) {
    if (iface == IF_DP4) extra = DP_LOCAL_OBJECT_EXTRA; /* local provider state in dplay.inc */
    if (!VTBL[iface]) {
        int n = 0; while (MNAMES[iface][n]) n++;
        VTBL[iface] = rtdata_alloc(4 * n);
        for (int m = 0; m < n; m++) W32(VTBL[iface] + 4 * m, G_COMFN + (iface * 64 + m) * 16);
    }
    /* c369: objects that are never freed (everything except the movie objects) live in their own region */
    int freed_later = (iface >= IF_AMMS && iface <= IF_BVID);
    uint32_t o = freed_later ? gheap_alloc(16 + extra) : comobj_alloc(16 + extra); memset(GP(o), 0, 16 + extra);
    W32(o, VTBL[iface]); W32(o + 4, 1); W32(o + 8, iface);
    if (!freed_later && com_live_n < (int)(sizeof com_live / sizeof com_live[0])) com_live[com_live_n++] = o;
    return o;
}
/* c383: lifted-code entry guards (lift.py ENTRY_GUARDS) on the GameOS sound-channel code (0x459a60 stream update in the
   sound thread, 0x456490 Stop, 0x456720 Play) ask here whether a channel's sound buffer pointer is a live DirectSound
   buffer. Pausing/unpausing once left a channel pointing at memory that is not one (vtable 8c8c8c8c) and the sound thread
   stopped the game. A bad pointer is reported and the call skipped. */
int host_dsb_bad(uint32_t obj, uint32_t at, uint32_t ret, uint32_t chan) {
    if (obj && !(obj & 3u) && R32(obj + 8) == IF_DSB && VTBL[IF_DSB] && R32(obj) == VTBL[IF_DSB]) return 0;
    static unsigned long total; total++;
    if (total <= 8 || total % 500 == 0) {
        fprintf(stderr, "[fix] sound channel %08x: buffer %08x is not a live DirectSound buffer (f_%06x called from %08x; %lu so far) - skipped, was a crash\n", chan, obj, at, ret, total);
        if (total <= 3) {
            if (chan) { fprintf(stderr, "[fix]   channel:"); for (int i = 0; i < 48; i++) fprintf(stderr, "%s%08x", (i % 8) ? " " : "\n[fix]     ", R32(chan + 4u * i)); fprintf(stderr, "\n"); }
            if (obj) { fprintf(stderr, "[fix]   buffer:"); for (int i = 0; i < 16; i++) fprintf(stderr, "%s%08x", (i % 8) ? " " : "\n[fix]     ", R32(obj + 4u * i)); fprintf(stderr, "\n"); } }
    }
    return 1;
}
/* c586: entry guard for the GameOS 3D-sound helper 0x456980 (calls IDirectSound3DBuffer::SetPosition through [obj]+0x4c,
   gen_patches.py c586): vanilla lunar04 stopped the game with a channel whose 3D interface pointer was no live object
   (vtable 0 -> "call to address 0", return 0x45699f). A bad pointer is reported and the call returns an error. */
int host_ds3d_bad(uint32_t obj, uint32_t ret) {
    if (obj && !(obj & 3u) && R32(obj + 8) == IF_DS3DB && VTBL[IF_DS3DB] && R32(obj) == VTBL[IF_DS3DB]) return 0;
    static unsigned long total; total++;
    if (total <= 8 || total % 500 == 0) fprintf(stderr, "[fix] 3D sound position: %08x is not a live 3D sound buffer (vtable %08x, called from %08x; %lu so far) - skipped, was a crash\n", obj, obj && !(obj & 3u) ? R32(obj) : 0, ret, total);
    return 1;
}
/* c369: every few seconds check that no COM object header was overwritten by the game; report the first hits with
   the bytes around them, so a stray write can be traced */
static void com_check(uint32_t frame) {
    static int reported;
    if (reported >= 4) return;
    for (int i = 0; i < com_live_n; i++) {
        uint32_t o = com_live[i], t = R32(o + 8);
        if (!o || (t < IF_COUNT && R32(o) == VTBL[t])) continue;
        fprintf(stderr, "[com] CORRUPTED object %08x (frame %u): vtable %08x refs %08x id %08x; expected vtable %08x\n", o, frame, R32(o), R32(o + 4), R32(o + 8), t < IF_COUNT ? VTBL[t] : 0);
        for (int k = -32; k < 48; k += 16) fprintf(stderr, "[com]   %08x: %08x %08x %08x %08x\n", o + k, R32(o + k), R32(o + k + 4), R32(o + k + 8), R32(o + k + 12));
        com_live[i] = 0;       /* report each object once */
        if (++reported >= 4) return;
    }
}
static void dev_switch(uint32_t dv);
int com_call(CPU *C, uint32_t t) {
    if (t < G_COMFN || t >= G_COMFN + IF_COUNT * 64 * 16) return 0;
    uint32_t k = (t - G_COMFN) / 16, iface = k / 64, m = k % 64;
    if (iface == IF_D3DDEV7 && m >= 3) dev_switch(ARG(0));   /* per-device render state */
    if (trace_imports > 1) fprintf(stderr, "[com] %s::%s this=%08x ret=%08x\n", IFNAME[iface], MNAMES[iface][m], ARG(0), R32(C->esp));
    if (!MIMPL[iface][m]) {   /* default: succeed and pop the arguments; logged once per method */
        static unsigned char logged[IF_COUNT][64];
        for (int k = 0; MCOUNT[k].iface; k++) if (!strcmp(MCOUNT[k].iface, IFNAME[iface]) && !strcmp(MCOUNT[k].m, MNAMES[iface][m])) {
            if (!logged[iface][m]) { logged[iface][m] = 1; fprintf(stderr, "[com] default S_OK for %s::%s (%d args)\n", IFNAME[iface], MNAMES[iface][m], MCOUNT[k].n); }
            if (iface >= IF_FG && MCOUNT[k].n >= 1 && ARG(1) && (!strncmp(MNAMES[iface][m], "get_", 4) || !strncmp(MNAMES[iface][m], "Get", 3))) W32(ARG(1), 0);
            C->eax = 0; C->esp += 4 + 4 * (1 + MCOUNT[k].n); return 1;
        }
        host_stop("COM method not implemented: %s::%s", IFNAME[iface], MNAMES[iface][m]);
    }
    { extern const char *volatile host_cur_dll, *volatile host_cur_name; const char *sd = host_cur_dll, *sn = host_cur_name;
      host_cur_dll = IFNAME[iface]; host_cur_name = MNAMES[iface][m]; { extern void host_note_call(uint32_t esp, const char *nm); host_note_call(C->esp, MNAMES[iface][m]); } MIMPL[iface][m](C); host_cur_dll = sd; host_cur_name = sn; }
    return 1;
}
/* IUnknown */
static void sref(const char *what, uint32_t o, uint32_t ret);
DEF(com_AddRef) { uint32_t o = ARG(0); W32(o + 4, R32(o + 4) + 1); sref("AddRef", o, R32(C->esp)); RET_STD(1, R32(o + 4)); }
static void com_destroy(uint32_t o);
DEF(com_Release) { uint32_t o = ARG(0); uint32_t r = R32(o + 4); sref("Release", o, R32(C->esp)); if (r) { W32(o + 4, --r); if (!r) com_destroy(o); } RET_STD(1, r); }

/* GUIDs by first dword */
#define IID_IDirectDraw7_0   0x15e65ec0u
#define IID_IDirect3D7_0     0xf5049e77u
#define IID_IDDGamma_0       0x69c11c3eu
#define IID_DDSurface7_0     0x06675a80u
static uint32_t g_dd7, g_d3d7;
static int qi_iface(uint32_t riid) {
    uint32_t d = R32(riid);
    if (d == 0x56a868a9u || d == 0x56a8689fu) return IF_FG; if (d == 0x56a868b1u) return IF_MCTL; if (d == 0x56a868b6u || d == 0x56a868c0u) return IF_MEV;
    if (d == 0x56a868b2u) return IF_MPOS; if (d == 0x56a868b3u) return IF_BAUD; if (d == 0x56a868b4u) return IF_VWIN; if (d == 0x56a868b5u) return IF_BVID;
    if (d == 0xf4104fceu || d == 0xb502d1bdu) return IF_DDMS; if (d == 0xf4104fcfu || d == 0xb502d1beu) return IF_DDSS; if (d == 0xbebe595cu || d == 0xb502d1bcu) return IF_AMMS;
    if (d == 0x2db72491u || d == 0x4fad1300u || d == 0x64fbdd0u) return IF_DPL; if (d == 0x0ab1c530u || d == 0x0ab1c531u || d == 0x2b74f7c0u || d == 0x6dd3ee8u) return IF_DP4;
    if (d == 0x279afa86u) return IF_DS3DB; if (d == 0x279afa84u) return IF_DS3DL; if (d == 0x279afa85u) return IF_DSB;
    if (d == IID_IDirectDraw7_0 || d == 0x6c14db80u || d == 0xb3a6f3e0u || d == 0x9c59509au) return IF_DD7;   /* DD1/2/4 share the leading vtable layout */ if (d == IID_IDirect3D7_0) return IF_D3D7;
    if (d == IID_IDDGamma_0) return IF_GAMMA; if (d == IID_DDSurface7_0) return IF_DDS7;
    if (d == 0x6c14db81u || d == 0x57805885u || d == 0xda044e00u || d == 0x0b2b8630u) return IF_DDS7;   /* IDirectDrawSurface 1/2/3/4: same object (amstream samples) */
    return -1;
}
DEF(com_QueryInterface) { uint32_t o = ARG(0), riid = ARG(1), out = ARG(2); int want = qi_iface(riid);
    fprintf(stderr, "[com] QueryInterface(%s, iid %08x) -> %s\n", IFNAME[R32(o + 8)], R32(riid), want >= 0 ? IFNAME[want] : "E_NOINTERFACE");
    if (want < 0) { W32(out, 0); RET_STD(3, 0x80004002u); }
    if (want == IF_DS3DB && R32(o + 8) == IF_DSB && !(R32(o + 44) & 0x10)) {
        /* c373 failed this like DirectSound. c397: GameOS then drops the channel's 3D flags (mod 0x8c8628) and the sound
           plays 2D at full volume wherever it is (pulse laser end clip of far mechs). Now the buffer becomes 3D (emulated
           volume / pan from its position) and the 3D interface is returned. MW4X64_STRICT3D=1 = old behaviour. */
        extern int a_buf_make3d(uint32_t id);   /* audio.h is included later (dsound.inc) */
        extern int a_is_mixer(void);
        static int strict = -1; if (strict < 0) { const char *e = getenv("MW4X64_STRICT3D"); strict = (e && *e) ? *e != '0' : !a_is_mixer(); }   /* c407: strict with DirectSound; c416: with our mixer the buffer becomes mixer 3D (MW4X64_STRICT3D=1 = strict) */
        if (strict || R32(o + 76) || !R32(o + 80) || !a_buf_make3d(R32(o + 80))) { W32(out, 0); RET_STD(3, 0x80004002u); }
        W32(o + 44, R32(o + 44) | 0x10);
        { static int n; if (n++ < 10) fprintf(stderr, "[sound] 3D interface asked for 2D buffer %08x (%u bytes, from %08x): made it emulated 3D\n", o, R32(o + 20), R32(C->esp)); } }
    if (want == (int)R32(o + 8)) { W32(o + 4, R32(o + 4) + 1); sref("QI", o, R32(C->esp)); W32(out, o); RET_STD(3, 0); }
    uint32_t n;
    if (want == IF_D3D7) { if (!g_d3d7) g_d3d7 = com_new(IF_D3D7, 0); n = g_d3d7; }
    else if (want == IF_DD7) { if (!g_dd7) g_dd7 = com_new(IF_DD7, 0); n = g_dd7; }
    else if (want == IF_DDMS || want == IF_DDSS || want == IF_AMMS) { n = o; W32(o + 4, R32(o + 4) + 1); }
    else if (want == IF_DSB || want == IF_DS3DB) { n = o; W32(o + 4, R32(o + 4) + 1); if (want == IF_DS3DB) { n = com_new(IF_DS3DB, 16); W32(n + 16, o); } }   /* c372: 3D object knows its buffer (holds one reference) */
    else { n = com_new(want, 64); if (want >= IF_FG && want <= IF_BVID && R32(o + 8) >= IF_FG && R32(o + 8) <= IF_BVID) W32(n + 20, R32(o + 20)); }   /* c376: graph interfaces keep their movie */
    W32(out, n); RET_STD(3, 0); }
static void com_init_iunknown(void) {
    for (int i = 0; i < IF_COUNT; i++) { MIMPL[i][0] = com_QueryInterface; MIMPL[i][1] = com_AddRef; MIMPL[i][2] = com_Release; }
}
#include "ddraw.inc"
#include "dsound.inc"
/* reference trace for big surfaces (movie textures), first 300 events: finds who keeps a surface alive */
static void sref(const char *what, uint32_t o, uint32_t ret) {
    static int n; if (n >= 300 || R32(o + 8) != IF_DDS7 || gheap_size(R32(o + S_MEM)) < 0x40000) return;
    n++; fprintf(stderr, "[sref] %-8s surf %08x refs %u ret %08x\n", what, o, R32(o + 4), ret);
}
/* free objects whose last reference is gone; only types that are never shared singletons (surfaces and the movie objects) */
static void com_destroy(uint32_t o) {
    int t = (int)R32(o + 8);
    sref("destroy", o, 0);
    if (t == IF_DDS7) {
        /* pixel memory goes through a quarantine (freed 256 surfaces later) and the object itself is kept, marked dead:
           a surface released one time too often must not let its memory be handed out again while the game still uses it */
        static uint32_t q[256]; static int qi;
        uint32_t mem = R32(o + S_MEM); W32(o + S_MEM, 0);
        if (is_mip_scratch(mem)) mem = 0;   /* c400: shared mip scratch is never freed */
        if (q[qi]) gheap_free(q[qi]); q[qi] = mem; qi = (qi + 1) & 255;
        if (R32(o + S_HID)) { r_tex_free(R32(o + S_HID)); W32(o + S_HID, 0); }
        uint32_t a = R32(o + S_ATTACH); W32(o + S_ATTACH, 0);           /* the attached surface (back buffer, mip level, z-buffer) is ours to release */
        if (a && a != o && R32(a + 8) == IF_DDS7 && R32(a + 4)) { W32(a + 4, R32(a + 4) - 1); if (!R32(a + 4)) com_destroy(a); }
        W32(o + 4, 0);
        static int nd; if (nd++ < 3) fprintf(stderr, "[com] surface %08x destroyed (object kept, memory quarantined)\n", o);
        return;
    }
    else if (t == IF_DDSS) { uint32_t s = R32(o + 16); if (s && R32(s + 8) == IF_DDS7 && R32(s + 4)) { sref("sample-", s, 0); W32(s + 4, R32(s + 4) - 1); if (!R32(s + 4)) com_destroy(s); } }
    else if (t == IF_AMMS) { static int n; if (++n <= 3) fprintf(stderr, "[movie] stream released\n");   /* kept: samples point at it */
        { extern void mv_close(int h); if (R32(o + 24)) { mv_close((int)R32(o + 24)); W32(o + 24, 0); } } return; }   /* c376: the movie itself is closed */
    else if (t == IF_DSB) { loop_end(o, "released while playing"); if (R32(o + 80)) { a_buf_free(R32(o + 80)); W32(o + 80, 0); } return; }    /* c372: stop + free the host sound buffer */
    else if (t == IF_DS3DB) { uint32_t s = R32(o + 16); W32(o + 16, 0); if (s && R32(s + 8) == IF_DSB && R32(s + 4)) { W32(s + 4, R32(s + 4) - 1); if (!R32(s + 4)) com_destroy(s); } return; }
    else if (!(t >= IF_AMMS && t <= IF_BVID)) return;
    W32(o, 0); W32(o + 8, 0xdead); gheap_free(o);
}
#include "dinput.inc"
#include "dplay.inc"
#include "amstream.inc"
