#!/usr/bin/env python3
"""c418: hand patches of generated parts that lift.py cannot express (control-flow changes inside a lifted function).
Usage: python gen_patches.py <gen folder>   - idempotent; run after a regeneration (lift.py / gen_full.py / fpu_static.py).

c418  0x63ab70 (projectile impact: direct hit + splash). The game gives the directly hit object only
      PercentageOfDamageToDirectHit of the damage (+0x24c of the projectile) and leaves it out of the splash loop,
      which hands (1 - that percentage) to every OTHER object in SplashRadius. A mortar landing next to a mech therefore
      did more damage (splash share) than one hitting it (direct share), and Gauss on vehicles lost the splash share.
      Now the directly hit object also gets the splash share once (same splash damage info as everybody else),
      so a direct hit = full damage (direct share on the hit zone + splash share spread like a near miss).
      host_direct_splash(): 0 = stock (MW4X64_DIRECTSPLASH=0), 1 = splash share as splash damage (default),
      2 = splash share with the weapon's own damage type.
c434  0x540670 (compost texture loader: obj, name -> name.bid into obj+0x30, size obj+0x2c): after the read the host gets
      (obj, name) - baked terrain light textures listed in mw4x/sunshadow_baked.txt are flattened (host/shadow.inc).
c460  0x4f2b03 (DrawShape return): host_mlr_drawshape_end, so draws can be tied to the shape being drawn.
c499  0x902994 (mod pulse module pg_ai_sweep): host_pulse_ai_stall (core.c) first - an AI pulse loop sound that plays
      while no bolt has left for max(2 x row+20, 0.6 s) is ended (pg_end 0x902617). MW4X64_AIPULSESTALL=0 = off.
c505  0x8c58cb: host_laser_beam (core.c) first - one attached beam per laser burst (laserbeam.inc).
c503  0x8c58cb (mod fire-sound hook in ProjectileWeapon update, skips 0x63c300 for LRMs after the first missile):
      host_laser_snd_skip (core.c) skips it for regular lasers after the first projectile of a burst (replaces c501's
      flare mute at 0x90236d). MW4X64_LASERSND=0 = off.
c499  0x8c5914 (mod missile steering): host_lrm_trace (core.c) logs the first 24 missiles' flight ([lrm] lines).
c483  0x8ee4e5 (mod jj_land hook in the airborne update 0x5e0820, after a ground hit): host_jj_ground (core.c) cancels the
      horizontal speed when a climbing mech is lifted onto a slope (it slid up mountains), and puts a mech that is still
      thrusting and barely descending on the ground without the landing events (walk cycle in the air); new label
      L_c483_lift before 0x8ee518. MW4X64_JJGROUND=0 = old.
c573  0x5ec0f0 (LBX mover impact): host_lbx_impact (core.c) sets SplashRadius 0 for cluster pellets.
c581  0xd69338 heat sink slot exemption removed (heat sinks take a component slot).
c585  0x8f164e / 0x8f17db (mod reload sounds: recycle loop sx_rch, reload-event sound sx_rl): host_old_reload() (Options >
      Video "Old reload sounds") makes their "sound overhaul off" test take the stock path (game's own reload sounds).
c587  0x5d10e6 / 0x5d1016 / 0x5d0f4a (ABL addweaponsalvage / addcomponentsalvage / addmechinstancesalvage award calls):
      host_salv_script holds the reward for the wrap-up selection (salvage.inc).
c586  0x456980 (GameOS 3D sound position helper): host_ds3d_bad (com.inc) skips a dead IDirectSound3DBuffer pointer.
c585  0x6850a3 (HUD weapon row renderer, after the ammo _itoa; 8 lifted copies): host_hud_ammo_prefix puts "S " / "C "
      (LB-X slug / cluster) in front of the player's LB-X ammo count (core.c).
c579  0x8bb77b (dynamic-salvage award loop, 4 lifted copies): host_salv_capture holds the items for the wrap-up selection;
      0x8abd81 (the mod's shell-callback hook, 2 copies): host_shell_cb answers callbacks 1000-1002 (salvage.inc).
c574  0x5c8490 / 0x5c8530 (script geteventflag / seteventflag): host_evflag_getname (0x5c84be), host_evflag_getres
      (0x5c8509, may turn a preset flag TRUE) and host_evflag_set (0x5c8584) - event flag log and test presets (evflags.inc).
c466  0x4e6ad0 (MLRPointLight per-vertex lighting): a vertex without a normal gets 0.7071 x colour x falloff, the light's
      intensity (+0x8) left out, unlike vertices with normals (N.L x intensity); at 0x4e6bb4 host_pl_nonormal() returns the
      factor for that case (shadow.inc: intensity, sunshadow.ini PointLightNoNormal=0 = stock 1.0) and counts both cases.
c453  0x5de5f0 (mech speed update): at 0x5ded6c host_speed_accel (MW3-style acceleration, MW4X64_ACCELDECAY), at 0x5dedb4
      host_speed_cap (downhill: the current speed may pass the top speed along with the target, MW4X64_DOWNHILL).
c621  0x50db40 (gosFX::ShardCloud::Draw, thiscall, ret 4): host_fx_shard_draw(effect) (rain.inc) first - the rain switch:
      the game's rain effect (specification named *rain*) being drawn turns the enhanced rain on; 1 = skip the draw
      (the enhanced rain replaces the game's rain cloud). Other ShardClouds (snow, sparks) are untouched.
c420  0x68e8b0 (HUD speed gauge draw): at the end (after the kph box lines) the target-speed box is drawn under the
      kph box (MW4X64_HUDSPEED=3). c422: with the game's own HUD calls (box, lines, text object) = identical style.
"""
import sys, os

HUD_BLOCK = r'''    {   /* c422 gen_patches.py: target-speed box drawn with the game's own HUD calls, like the kph box above it
           (box 0x5b82e0 colour 0xfa007d00, connector lines 0x5b8620, text object [gauge+0x70] with "%dkph") */
        extern int host_hud_current_speed(void); extern uint32_t host_hud_mech, host_hud_gauge; extern void host_kph_str(uint32_t dst, int v);
        uint32_t T_ = host_hud_gauge ? R32(host_hud_gauge + 0x70u) : 0u;
        if (host_hud_current_speed() == 3 && host_hud_mech && T_) {
            uint32_t sv_esp_ = esp, s_; float tg_ = RF32(host_hud_mech + 0x440u), cur_ = RF32(host_hud_gauge + 0x68u);
#define HUDC_SYNC C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; C->top = Tb;
#define HUDC_LOAD eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi; Tb = C->top; for (int k_ = 0; k_ < 8; k_++) L[k_] = F[(Tb + (uint32_t)k_) & 7u];
#define HUDC_PUSH(v) do { esp -= 4; W32(esp, (uint32_t)(v)); } while (0)
#define HUDC_CALL(fn) do { HUDC_PUSH(0x68f0bcu); HUDC_SYNC fn(C); HUDC_LOAD } while (0)
#define HUDC_ICALL(a) do { uint32_t t_ = (a); HUDC_PUSH(0x68f0bcu); HUDC_SYNC call_guest(C, t_); HUDC_LOAD } while (0)
#define HUDC_F(x) ({ float f_ = (x); uint32_t u_; memcpy(&u_, &f_, 4); u_; })
            /* box 506,560 - 548,578 (the kph box is 506,537 - 548,555) */
            HUDC_PUSH(0xfa007d00u); HUDC_PUSH(578); HUDC_PUSH(548); HUDC_PUSH(560); HUDC_PUSH(506); HUDC_CALL(f_5b82e0); esp += 0x14;
            /* connector: the kph box line comes in at x 498..506, y 549; continue it down to the new box */
            HUDC_PUSH(0xfa007d00u); HUDC_PUSH(569); HUDC_PUSH(498); HUDC_PUSH(549); HUDC_PUSH(498); HUDC_CALL(f_5b8620); esp += 0x14;
            HUDC_PUSH(0xfa007d00u); HUDC_PUSH(569); HUDC_PUSH(506); HUDC_PUSH(569); HUDC_PUSH(498); HUDC_CALL(f_5b8620); esp += 0x14;
            /* text = target, laid out and coloured exactly like the kph text */
            esp -= 48; s_ = esp; host_kph_str(s_, (int)tg_);
            HUDC_PUSH(0); HUDC_PUSH(0); HUDC_PUSH(s_); ecx = T_; HUDC_CALL(f_5b9b70);
            HUDC_PUSH(HUDC_F(560.0f)); HUDC_PUSH(HUDC_F(506.0f)); ecx = T_; HUDC_CALL(f_5b9b30);
            HUDC_PUSH(HUDC_F(578.0f)); HUDC_PUSH(HUDC_F(548.0f)); ecx = T_; HUDC_CALL(f_5b9b50);
            HUDC_PUSH(0xffu); if (tg_ >= 0.0f) { HUDC_PUSH(0); HUDC_PUSH(0xffu); } else { HUDC_PUSH(0xffu); HUDC_PUSH(0); } HUDC_PUSH(0); ecx = T_; HUDC_CALL(f_68f0d0);
            HUDC_PUSH(s_ + 32u); HUDC_PUSH(s_ + 36u); ecx = T_; HUDC_ICALL(R32(R32(T_) + 0xcu));     /* measure: width -> s_+36, height -> s_+32 */
            { double w_ = (double)R32(s_ + 36u), h_ = (double)R32(s_ + 32u);
              HUDC_PUSH(1); esp -= 12; WF32(esp, (float)(527.0 - w_ * 0.5)); WF32(esp + 4u, (float)(569.0 - h_ * 0.5)); WF32(esp + 8u, 0.9f); }
            ecx = T_; HUDC_ICALL(R32(R32(T_) + 0x14u));                                              /* draw */
            /* give the text object its current-speed text back (0x66fea0 only sets it when the value changes) */
            host_kph_str(s_, (int)cur_); HUDC_PUSH(0); HUDC_PUSH(0); HUDC_PUSH(s_); ecx = T_; HUDC_CALL(f_5b9b70);
            esp = sv_esp_;
#undef HUDC_SYNC
#undef HUDC_LOAD
#undef HUDC_PUSH
#undef HUDC_CALL
#undef HUDC_ICALL
#undef HUDC_F
        } }
'''

PATCHES = [
    # c669: Skirmish lancemate commands - every lancemate key ends in 0x5a92b0 (thiscall, the command number on the stack)
    ('part_005a.c', 'void f_5a92b0(CPUR C) {\n', 'void f_5a92b0(CPUR C) {\n    extern void host_skirmish_order_key(CPU *); host_skirmish_order_key(C);   /* c669 gen_patches.py (skirmish_orders.inc) */\n'),
    ("part_006a.c", 'void f_6a3df0(CPUR C) {\n', 'void f_6a3df0(CPUR C) {\n    extern int host_campaign_order_voice(CPU *); if (host_campaign_order_voice(C)) return;\n'),
    ("part_005b.c", 'void f_5b9b70(CPUR C) {\n', 'void f_5b9b70(CPUR C) {\n    extern void host_skirmish_score_text(CPU *); host_skirmish_score_text(C);\n'),
    ('part_0067.c', 'void f_672e00(CPUR C) {\n', 'void f_672e00(CPUR C) {\n    extern void host_skirmish_score_widget(uint32_t, int); host_skirmish_score_widget(C->ecx, 0);\n'),
    ('part_0067.c', 'void f_673160(CPUR C) {\n', 'void f_673160(CPUR C) {\n    extern void host_skirmish_score_widget(uint32_t, int); host_skirmish_score_widget(C->ecx, 1);\n'),
    ('part_0067.c', 'void f_673810(CPUR C) {\n', 'void f_673810(CPUR C) {\n    extern int host_skirmish_score_value(CPU *, int); if (host_skirmish_score_value(C, 0)) return;\n'),
    ('part_0067.c', 'void f_673890(CPUR C) {\n', 'void f_673890(CPUR C) {\n    extern int host_skirmish_score_value(CPU *, int); if (host_skirmish_score_value(C, 1)) return;\n'),
    ('part_0066.c', 'void f_66c3b0(CPUR C) {\n', 'void f_66c3b0(CPUR C) {\n    extern int host_skirmish_score_label(CPU *); if (host_skirmish_score_label(C)) return;\n'),
    ('part_0068.c',
     'void f_68e8b0(CPUR C) {\n',
     'void f_68e8b0(CPUR C) {\n    extern void host_skirmish_hud_frame(CPU *); host_skirmish_hud_frame(C);\n'),
    # (part, unique anchor, replacement)  - anchor must occur exactly once; replacement contains the anchor text
    ('part_0063.c',
     'void f_63ab70(CPUR C) {\n',
     'void f_63ab70(CPUR C) {\n    int dsx_extra = 0; uint32_t dsx_type = 0; extern int host_direct_splash(void);   /* c418 gen_patches.py */\n'),
    ('part_0063.c',
     '    /* 63abe1: mov    BYTE PTR [esp+0x8c],al */\n    W8((uint32_t)(esp+0x8cu), (eax&0xffu));\n',
     '    /* 63abe1: mov    BYTE PTR [esp+0x8c],al */\n    W8((uint32_t)(esp+0x8cu), (eax&0xffu)); dsx_type = eax & 0xffu;   /* c418: direct hit damage type */\n'),
    ('part_0063.c',
     '    /* 63ad51: lea    ecx,[ebp+0x14] */\n',
     'L_63ad51:   /* c418 */\n    /* 63ad51: lea    ecx,[ebp+0x14] */\n'),
    ('part_0063.c',
     '    /* 63add3: mov    BYTE PTR [esp+0x54],0x3 */\n    W8((uint32_t)(esp+0x54u), 0x3u);\n',
     '    /* 63add3: mov    BYTE PTR [esp+0x54],0x3 */\n    W8((uint32_t)(esp+0x54u), 0x3u); if (dsx_extra && host_direct_splash() == 2) W8((uint32_t)(esp+0x54u), dsx_type);   /* c418 */\n'),
    ('part_0063.c',
     'L_63ade9:\n',
     'L_63ade9:\n    if (dsx_extra) goto L_63adfd;   /* c418: the extra splash for the directly hit object is done */\n'),
    ('part_0063.c',
     'L_63adfd:\n',
     'L_63adfd:\n'
     '    if (!dsx_extra && host_direct_splash()) {   /* c418: give the directly hit object its splash share too (see gen_patches.py) */\n'
     '        uint32_t tg_ = R32(edi + 0x8u), sp_ = R32(R32(0x822cccu)) ^ R32(0x822cc8u); sp_ = R32(sp_ + 0x1cu) ^ 0x85739531u;\n'
     '        float p_ = RF32(esi + 0x24cu);\n'
     '        if (tg_ && tg_ != sp_ && p_ >= 0.0f && p_ < 0.999f) { dsx_extra = 1; ebx = 0; ebp = tg_;\n'
     '            WF32(esp + 0x7cu, (1.0f - p_) * RF32(esi + 0x228u)); WF32(esp + 0x14u, (1.0f - p_) * RF32(esi + 0x22cu)); goto L_63ad51; } }\n'),
    ('part_0054.c',
     '    /* 540719: lea    ecx,[ebp-0x34] */\n',
     '    { extern void host_compost_loaded(uint32_t obj, uint32_t name); host_compost_loaded(edi, ebx); }   /* c434 gen_patches.py: compost texture .bid loaded (obj+0x30 data, +0x2c size) */\n'
     '    /* 540719: lea    ecx,[ebp-0x34] */\n'),
    ('part_0068.c',
     '    /* 68f0bc: add    esp,0x3c */\n',
     HUD_BLOCK + '    /* 68f0bc: add    esp,0x3c */\n'),
    ('part_005d.c',
     'L_5ded6c:\n    /* 5ded6c: fld    DWORD PTR [esp+0x10] */\n',
     'L_5ded6c:\n    { extern void host_speed_accel(uint32_t m, float vb, float vf); host_speed_accel(esi, RF32(ebp + 0x2c0u), RF32(esp + 0x10u)); }   /* c453 gen_patches.py: MW3-style acceleration (core.c) */\n    /* 5ded6c: fld    DWORD PTR [esp+0x10] */\n'),
    ('part_005d.c',
     'L_5dedb4:\n    /* 5dedb4: fld    DWORD PTR [esi+0x438] */\n',
     'L_5dedb4:\n    { extern void host_speed_cap(uint32_t m); host_speed_cap(esi); }   /* c453 gen_patches.py: downhill current speed may pass the top speed with the target (core.c) */\n    /* 5dedb4: fld    DWORD PTR [esi+0x438] */\n'),
    ('part_004f.c',
     '    /* 4f2b03: ret    0x4 */\n',
     '    { extern void host_mlr_drawshape_end(void); host_mlr_drawshape_end(); }   /* c460 gen_patches.py: end of MLRClipper::DrawShape (shadow.inc: draws after this are not that shape\'s) */\n    /* 4f2b03: ret    0x4 */\n'),    ('part_004e.c',
     '    (L[7] = (FPT)((FPT)RF32((uint32_t)(0x7555acu))));\n    /* 4e6bb4: je     0x4e6bd2 */\n    if (zf) goto L_4e6bd2;\n',
     '    (L[7] = (FPT)((FPT)RF32((uint32_t)(0x7555acu))));\n    /* 4e6bb4: je     0x4e6bd2 */\n    { extern float host_pl_nonormal(uint32_t light, int nonormal); float k_ = host_pl_nonormal(ecx, zf); if (zf) L[7] = L[7] * (FPT)k_; }   /* c466 gen_patches.py: point light on a vertex without a normal: 0.7071 x colour, the light intensity was left out (shadow.inc) */\n    if (zf) goto L_4e6bd2;\n'),
    ('part_005e.c',
     '    /* 8ee4e7: je     0x5e0a69 */\n    if (zf) goto L_5e0a69;\n',
     '    /* 8ee4e7: je     0x5e0a69 */\n    if (zf) goto L_5e0a69;\n    { extern int host_jj_ground(uint32_t m, uint32_t bp); if (host_jj_ground(esi, ebp)) goto L_c483_lift; }   /* c483 gen_patches.py: jump jets at a ground hit (core.c) */\n'),
    ('part_008c.c',
     'void f_8c5914(CPUR C) {\n',
     'void f_8c5914(CPUR C) {\n    { extern void host_lrm_trace(uint32_t m); host_lrm_trace(C->ecx); }   /* c499 gen_patches.py: missile flight trace (core.c) */\n'),
    ('part_008c.c',
     'void f_8c58cb(CPUR C) {\n',
     'void f_8c58cb(CPUR C) {\n    { extern void host_laser_beam(CPU *C); host_laser_beam(C); }   /* c505: laser beam (core.c, laserbeam.inc) */\n    { extern int host_laser_snd_skip(CPU *C); if (host_laser_snd_skip(C)) { C->esp += 4; return; } }   /* c503 gen_patches.py: one fire sound per laser burst (core.c) */\n'),
    ('part_0090.c',
     'void f_902994(CPUR C) {\n',
     'void f_902994(CPUR C) {\n    { extern void host_pulse_ai_stall(CPU *C); host_pulse_ai_stall(C); }   /* c499 gen_patches.py: AI pulse loop without bolts is stopped (core.c) */\n'),
    ('part_005e.c',
     '    /* 8ee518: inc    DWORD PTR ds:0x8ef84c */\n',
     'L_c483_lift:   /* c483: put on the ground without landing */\n    /* 8ee518: inc    DWORD PTR ds:0x8ef84c */\n'),
    ('part_0040.c',
     'void f_40f310(CPUR C) {\n',
     'void f_40f310(CPUR C) {\n    { extern int host_lzw_hit(CPU *C); if (host_lzw_hit(C)) return; }   /* c528 gen_patches.py: archive unpack cache (core.c) */\n'),
    ('part_0040.c',
     'L_40f4cf:\n    /* 40f4cf: sub    edi,DWORD PTR [ebp+0x8] */\n',
     'L_40f4cf:\n    { extern void host_lzw_store(uint32_t dst, uint32_t end, uint32_t src, uint32_t len); host_lzw_store(R32(ebp + 0x8u), edi, R32(ebp + 0xcu), R32(ebp + 0x10u)); }   /* c528 */\n    /* 40f4cf: sub    edi,DWORD PTR [ebp+0x8] */\n'),
    # c535: helicopter deaths (core.c host_heli_landed / host_heli_fall_timeout)
    ('part_008f.c',
     '    f_53f740(C);\n    eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi;\n    /* 8f2e0e: mov    DWORD PTR [edi+0x2c],0x0 */\n',
     '    f_53f740(C);\n    eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi;\n    { extern void host_heli_landed(CPU *C, uint32_t heli); C->esp = esp; host_heli_landed(C, esi); }   /* c535 gen_patches.py: end the death trail (core.c) */\n    /* 8f2e0e: mov    DWORD PTR [edi+0x2c],0x0 */\n'),
    ('part_008f.c',
     '    /* 8f2de7: jmp    0x8f2e7e */\n    goto L_8f2e7e;\n',
     '    /* 8f2de7: jmp    0x8f2e7e */\n    { extern int host_heli_fall_timeout(uint32_t ms, uint32_t heli); if (host_heli_fall_timeout(eax, esi)) { C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; f_8f2dec(C); return; } }   /* c535: no ground hit for too long -> land (core.c) */\n    goto L_8f2e7e;\n',
     10),
    # c538: infantry stomp + infantry keep their own body at death (core.c host_stomp* / host_inf_*)
    ('part_005d.c',
     '    /* 5dc61a: shr    eax,0x13 */\n',
     '    { extern void host_stomp_contact(CPU *C, uint32_t self, uint32_t other, float rel2, float thr); C->esp = esp; host_stomp_contact(C, ebp, esi, RF32(esp + 0x18u), RF32(esp + 0x54u)); }   /* c538 gen_patches.py: infantry contact log (core.c) */\n    /* 5dc61a: shr    eax,0x13 */\n'),
    ('part_005d.c',
     '    /* 5dcb41: call   0x53ac90 */\n    esp -= 4; W32(esp, 0x5dcb46u);\n',
     '    /* 5dcb41: call   0x53ac90 */\n    { extern void host_stomp(CPU *C, uint32_t self, uint32_t other, uint32_t msg); C->esp = esp; host_stomp(C, ebp, esi, R32(esp)); }   /* c538 gen_patches.py: stomp (core.c) */\n    esp -= 4; W32(esp, 0x5dcb46u);\n'),
    ('part_005d.c',
     '    f_53ac90(C);\n    eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi; Tb = C->top; L[0] = F[(Tb + 0u) & 7u]; L[1] = F[(Tb + 1u) & 7u]; L[2] = F[(Tb + 2u) & 7u]; L[3] = F[(Tb + 3u) & 7u]; L[4] = F[(Tb + 4u) & 7u]; L[5] = F[(Tb + 5u) & 7u]; L[6] = F[(Tb + 6u) & 7u]; L[7] = F[(Tb + 7u) & 7u];\nL_5dcb46:\n',
     '    f_53ac90(C);\n    eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi; Tb = C->top; L[0] = F[(Tb + 0u) & 7u]; L[1] = F[(Tb + 1u) & 7u]; L[2] = F[(Tb + 2u) & 7u]; L[3] = F[(Tb + 3u) & 7u]; L[4] = F[(Tb + 4u) & 7u]; L[5] = F[(Tb + 5u) & 7u]; L[6] = F[(Tb + 6u) & 7u]; L[7] = F[(Tb + 7u) & 7u];\n    { extern void host_stomp_after(uint32_t self); host_stomp_after(ebp); }   /* c538 */\nL_5dcb46:\n'),
    ('part_005d.c',
     '    /* 5ddc09: mov    DWORD PTR [esi+0x18],eax */\n    W32((uint32_t)(esi+0x18u), eax);\n',
     '    /* 5ddc09: mov    DWORD PTR [esi+0x18],eax */\n    W32((uint32_t)(esi+0x18u), eax);\n    { extern void host_inf_keepvis(CPU *C, uint32_t mech, uint32_t node); C->esp = esp; host_inf_keepvis(C, ebp, esi); }   /* c538 gen_patches.py: infantry keep their body (core.c) */\n',
     2),
    ('part_005d.c',
     '    W32((uint32_t)(esi+0x18u), r);\n    /* 5dddfa: mov    eax,DWORD PTR [esi] */\n',
     '    W32((uint32_t)(esi+0x18u), r);\n    { extern void host_inf_keepvis(CPU *C, uint32_t mech, uint32_t node); C->esp = esp; host_inf_keepvis(C, ebp, esi); }   /* c538 */\n    /* 5dddfa: mov    eax,DWORD PTR [esi] */\n',
     2),
    ('part_0064.c',
     'void f_646d50(CPUR C) {\n',
     'void f_646d50(CPUR C) {\n    { extern int host_inf_nospawn(CPU *C, uint32_t obj); if (host_inf_nospawn(C, C->ecx)) { C->eax = 0; C->esp += 8; return; } }   /* c538 gen_patches.py: no infantry_destroyed body (core.c) */\n'),
    # c541: small camera views (target window) keep their viewport's aspect (core.c host_view_aspect)
    ('part_0052.c',
     'void f_528800(CPUR C) {\n',
     'void f_528800(CPUR C) {\n    { extern void host_view_aspect(CPU *C, uint32_t cam); host_view_aspect(C, C->ecx); }   /* c541 gen_patches.py: StartDraw - view aspect (core.c) */\n'),
    # c542: infantry / battle armour give no salvage (core.c host_no_salvage) - replaces Codex's filter that read the handle's vtable
    ('part_008b.c',
     '    if (R32(eax) == 0x429u) {\n        uint32_t model = R32(esi + 0x78u);\n        if (model) {\n            uint32_t mech_id = R32(model + 0x630u);\n            if (mech_id >= 200u && mech_id <= 205u) goto L_8bb643;\n        }\n    }\n',
     '    if (R32(eax) == 0x429u) {   /* c542 gen_patches.py: game model via the handle getter (core.c host_no_salvage) */\n        extern int host_no_salvage(CPU *C, uint32_t mech); C->esp = esp;\n        if (host_no_salvage(C, esi)) goto L_8bb643;\n    }\n'),
    # c542: no recoil kick from missile launchers (core.c host_recoil_skip)
    ('part_008a.c',
     'void f_8a33f3(CPUR C) {\n',
     'void f_8a33f3(CPUR C) {\n    { extern int host_recoil_skip(uint32_t weapon); if (host_recoil_skip(C->ecx)) { C->esp += 8; return; } }   /* c542 gen_patches.py: missile launchers give no recoil (core.c); eax (record) returned unchanged */\n'),
    # c552: LBX cluster shot (core.c host_lbx) at the LBX spawn body inside Codex's AI aim wrapper f_9200ec
    ('part_0092.c',
     'L_5e7320:\n    /* 5e7320: sub    esp,0x1d8 */\n',
     'L_5e7320:\n    { extern int host_lbx(CPU *C); C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; C->top = Tb & 7u;   /* c552 gen_patches.py: LBX cluster shot (core.c host_lbx) */\n      if (host_lbx(C)) return;\n      eax=C->eax; ecx=C->ecx; edx=C->edx; ebx=C->ebx; esp=C->esp; ebp=C->ebp; esi=C->esi; edi=C->edi; Tb = C->top; L[0] = F[(Tb + 0u) & 7u]; L[1] = F[(Tb + 1u) & 7u]; L[2] = F[(Tb + 2u) & 7u]; L[3] = F[(Tb + 3u) & 7u]; L[4] = F[(Tb + 4u) & 7u]; L[5] = F[(Tb + 5u) & 7u]; L[6] = F[(Tb + 6u) & 7u]; L[7] = F[(Tb + 7u) & 7u]; }\n    /* 5e7320: sub    esp,0x1d8 */\n'),
    # c552: LBX constructor - LBX weapons get their own (forked) class table (core.c host_lbx_ctor)
    ('part_005e.c',
     '    /* 5e72ce: mov    DWORD PTR [esi],0x768740 */\n    W32((uint32_t)(esi), 0x768740u);\n',
     '    /* 5e72ce: mov    DWORD PTR [esi],0x768740 */\n    W32((uint32_t)(esi), 0x768740u);\n    { extern void host_lbx_ctor(CPU *C, uint32_t w); C->esp = esp; host_lbx_ctor(C, esi); }   /* c552 gen_patches.py: LBX weapons get the LBX cluster class table (core.c) */\n'),
    # c573: LBX cluster pellets hit without splash (core.c host_lbx_impact) at the top of the LBX mover impact 0x5ec0f0
    ('part_005e.c',
     'L_5ec0f0:\n    /* 5ec0f0: sub    esp,0xc */\n',
     'L_5ec0f0:\n    { extern void host_lbx_impact(uint32_t mover); host_lbx_impact(ecx); }   /* c573 gen_patches.py: pellets without splash (core.c) */\n    /* 5ec0f0: sub    esp,0xc */\n'),
    # c574: campaign event flags (evflags.inc) - geteventflag name / result, seteventflag name + value
    ('part_005c.c',
     '    /* 5c84be: mov    ecx,DWORD PTR ds:0x8475d4 */\n',
     '    { extern void host_evflag_getname(uint32_t name); host_evflag_getname(eax); }   /* c574 gen_patches.py: GetEventFlag name (evflags.inc) */\n    /* 5c84be: mov    ecx,DWORD PTR ds:0x8475d4 */\n'),
    ('part_005c.c',
     'L_5c8509:\n    /* 5c8509: xor    eax,eax */\n',
     'L_5c8509:\n    { extern uint32_t host_evflag_getres(uint32_t r); ebx = (ebx & 0xffffff00u) | (host_evflag_getres(ebx & 0xffu) & 0xffu); }   /* c574 gen_patches.py: GetEventFlag result (evflags.inc) */\n    /* 5c8509: xor    eax,eax */\n'),
    ('part_005c.c',
     '    /* 5c8584: cmp    ecx,0x1 */\n',
     '    { extern uint32_t host_evflag_set(uint32_t name, uint32_t val); ecx = host_evflag_set(esi, ecx); }   /* c574 gen_patches.py: SetEventFlag (evflags.inc) */\n    /* 5c8584: cmp    ecx,0x1 */\n'),
    # c579: battlefield salvage selection (salvage.inc)
    ('part_008b.c',
     '    /* 8bb77b: xor    esi,esi */\n',
     '    { extern void host_salv_capture(CPU *C, uint32_t camp); C->esp = esp; host_salv_capture(C, ebp); }   /* c579 gen_patches.py: salvage held for selection (salvage.inc) */\n    /* 8bb77b: xor    esi,esi */\n', 4),
    ('part_0057.c',
     'L_8abd81:\n    /* 8abd81: mov    eax,DWORD PTR [esp+0xc] */\n',
     'L_8abd81:\n    { extern int host_shell_cb(CPU *C, uint32_t args); C->esp = esp; if (host_shell_cb(C, R32(esp + 0xcu))) { eax = 1u; esp += 4 + 12; C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; return; } }   /* c579 gen_patches.py: host shell callbacks 1000+ (salvage.inc) */\n    /* 8abd81: mov    eax,DWORD PTR [esp+0xc] */\n'),
    ('part_008a.c',
     'L_8abd81:\n    /* 8abd81: mov    eax,DWORD PTR [esp+0xc] */\n',
     'L_8abd81:\n    { extern int host_shell_cb(CPU *C, uint32_t args); C->esp = esp; if (host_shell_cb(C, R32(esp + 0xcu))) { eax = 1u; esp += 4 + 12; C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; return; } }   /* c579 gen_patches.py: host shell callbacks 1000+ (salvage.inc) */\n    /* 8abd81: mov    eax,DWORD PTR [esp+0xc] */\n'),
    # c581: heat sinks take a component slot again (user, for realism; c261 did the same in the old EXE, c262 reverted it):
    # the slot rule f_d69323 exempted id 0x87 (135 heat sink) like -1; the compare now never matches (jump jets / searchlight unchanged)
    ('part_00d6.c',
     '    /* d69338: cmp    eax,0x87 */\n    a = eax; b = 0x87u;\n',
     '    /* d69338: cmp    eax,0x87 */\n    a = eax; b = 0xffffffffu;   /* c581 gen_patches.py: heat sinks take a slot */\n'),
    # c585: Old reload sounds option - the mod's reload hooks see their master switch 0x8f1d60 as 0
    ('part_0063.c',
     '    /* 8f164e: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    a = R32((uint32_t)(0x8f1d60u)); b = 0x0u;\n',
     '    /* 8f164e: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    { extern int host_old_reload(void); a = host_old_reload() ? 0u : R32((uint32_t)(0x8f1d60u)); } b = 0x0u;   /* c585 gen_patches.py: old reload sounds */\n'),
    ('part_008f.c',
     '    /* 8f164e: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    a = R32((uint32_t)(0x8f1d60u)); b = 0x0u;\n',
     '    /* 8f164e: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    { extern int host_old_reload(void); a = host_old_reload() ? 0u : R32((uint32_t)(0x8f1d60u)); } b = 0x0u;   /* c585 gen_patches.py: old reload sounds */\n'),
    ('part_008f.c',
     '    /* 8f17db: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    a = R32((uint32_t)(0x8f1d60u)); b = 0x0u;\n',
     '    /* 8f17db: cmp    DWORD PTR ds:0x8f1d60,0x0 */\n    { extern int host_old_reload(void); a = host_old_reload() ? 0u : R32((uint32_t)(0x8f1d60u)); } b = 0x0u;   /* c585 gen_patches.py: old reload sounds */\n'),
    # c585: LB-X slug / cluster letter before the HUD ammo count
    ('part_0068.c',
     '    /* 6850a3: push   0x0 */\n',
     '    { extern void host_hud_ammo_prefix(CPU *C, uint32_t row, uint32_t buf); C->esp = esp; host_hud_ammo_prefix(C, ebp, esp + 0xbcu); }   /* c585 gen_patches.py: LB-X S/C (core.c) */\n    /* 6850a3: push   0x0 */\n', 1),
    ('part_008a.c',
     '    /* 6850a3: push   0x0 */\n',
     '    { extern void host_hud_ammo_prefix(CPU *C, uint32_t row, uint32_t buf); C->esp = esp; host_hud_ammo_prefix(C, ebp, esp + 0xbcu); }   /* c585 gen_patches.py: LB-X S/C (core.c) */\n    /* 6850a3: push   0x0 */\n', 3),
    ('part_0090.c',
     '    /* 6850a3: push   0x0 */\n',
     '    { extern void host_hud_ammo_prefix(CPU *C, uint32_t row, uint32_t buf); C->esp = esp; host_hud_ammo_prefix(C, ebp, esp + 0xbcu); }   /* c585 gen_patches.py: LB-X S/C (core.c) */\n    /* 6850a3: push   0x0 */\n', 4),
    # c586: GameOS 3D sound position helper - skip a dead 3D buffer pointer instead of calling address 0 (com.inc)
    ('part_0045.c',
     '    /* 456980: push   ebp */\n',
     '    { extern int host_ds3d_bad(uint32_t obj, uint32_t ret); if (host_ds3d_bad(R32(esp + 4u), R32(esp))) { eax = 0x80004005u; esp += 24; C->eax=eax; C->ecx=ecx; C->edx=edx; C->ebx=ebx; C->esp=esp; C->ebp=ebp; C->esi=esi; C->edi=edi; return; } }   /* c586 gen_patches.py */\n    /* 456980: push   ebp */\n'),
    # c587: mission-script salvage held for the selection (salvage.inc host_salv_script): skip the award call, as the call would return
    ('part_005d.c',
     '    /* 5d10e6: call   0x5ed590 */\n',
     '    { extern int host_salv_script(CPU *C, int kind, uint32_t name, uint32_t count); C->esp = esp; if (host_salv_script(C, 0, R32(esp), R32(esp + 4u))) { esp += 8; goto L_5d10eb; } }   /* c587 gen_patches.py */\n    /* 5d10e6: call   0x5ed590 */\n'),
    ('part_005d.c',
     '    /* 5d1016: call   0x5ed4c0 */\n',
     '    { extern int host_salv_script(CPU *C, int kind, uint32_t name, uint32_t count); C->esp = esp; if (host_salv_script(C, 1, R32(esp), R32(esp + 4u))) { esp += 8; goto L_5d101b; } }   /* c587 gen_patches.py */\n    /* 5d1016: call   0x5ed4c0 */\n'),
    ('part_005d.c',
     '    /* 5d0f4a: call   0x661a70 */\n',
     '    { extern int host_salv_script(CPU *C, int kind, uint32_t name, uint32_t count); C->esp = esp; if (host_salv_script(C, 2, R32(esp), R32(esp + 4u))) { esp += 8; goto L_5d0f4f; } }   /* c587 gen_patches.py */\n    /* 5d0f4a: call   0x661a70 */\n'),
    # Refresh live laser muzzles in firing and recycle without extending beam lifetime.
    ('part_0063.c', '    /* 634130: push   ecx */\n', '    { extern void host_laser_track_muzzle(CPU *C); C->ecx = ecx; C->esp = esp; host_laser_track_muzzle(C); }\n    /* 634130: push   ecx */\n', 1),
    ('part_0063.c', '    /* 634290: push   esi */\n', '    { extern void host_laser_track_muzzle(CPU *C); C->ecx = ecx; C->esp = esp; host_laser_track_muzzle(C); }\n    /* 634290: push   esi */\n', 1),
    ('part_008c.c', '    /* 634290: push   esi */\n', '    { extern void host_laser_track_muzzle(CPU *C); C->ecx = ecx; C->esp = esp; host_laser_track_muzzle(C); }\n    /* 634290: push   esi */\n', 3),
    ('part_008a.c', '    /* 8a3b25: frstor [esp] */\n', '    { extern float host_hatchet_preview_pose(uint32_t owner); float angle = host_hatchet_preview_pose(R32(ebp + 0xc4u)); if (angle != 0.0f) WF32(esp + 0x94u, RF32(esp + 0x94u) + angle); }\n    /* 8a3b25: frstor [esp] */\n', 3),
    ('part_005d.c', 'L_5de5f0:\n    /* 5de5f0: sub    esp,0x10 */\n', 'L_5de5f0:\n    { extern void host_hatchet_preview_tick(CPU *C); C->ecx = ecx; C->esp = esp; host_hatchet_preview_tick(C); }\n    /* 5de5f0: sub    esp,0x10 */\n'),
    ('part_005f.c', '    /* 5fbb53: fld    DWORD PTR [edi+0xc] */\n',
     '    { extern void host_cinematic_trace(uint32_t camera, uint32_t viewport); host_cinematic_trace(ebp, esi); }\n    /* 5fbb53: fld    DWORD PTR [edi+0xc] */\n'),
    ('part_008b.c', '    /* 8bb3cb: je     0x8bb643 */\n    if (zf) goto L_8bb643;',
     '    /* ABL Destroy uses this same death path. Retain the DS enable flag and let\n       the usual team, alive and equipment checks determine eligibility. */\n    if (!R32(0x8bbdcfu)) goto L_8bb643;'),
    ('part_008b.c', '    /* 8b4565: mov    ecx,0x3 */\n', '    { extern int host_c3_intercept(void); if (host_c3_intercept()) goto L_c3_intercept_done; }\n    /* 8b4565: mov    ecx,0x3 */\n', 14),
    ('part_008b.c', '    /* 8b462e: xor    edx,edx */\n', 'L_c3_intercept_done:\n    /* 8b462e: xor    edx,edx */\n', 15),
    ('part_008d.c', '    /* 8da004: fld    DWORD PTR ds:0x8da17c */\n', '    { extern int host_zoom_bracket_fits(uint32_t bracket); if (!host_zoom_bracket_fits(eax)) goto L_8da0a8; }\n    /* 8da004: fld    DWORD PTR ds:0x8da17c */\n', 2),
    ('part_0065.c', '    /* 658640: jmp    0x92a014 */\n', '    if (R8(R32(esp + 8u)) < 2u) { W32(R32(esp + 12u), 0); C->eax = 0; C->esp = esp + 16u; return; }\n    /* 658640: jmp    0x92a014 */\n', 1),
    ('part_0065.c', '    /* 658f87: push   0x0 */\n', '    if (R32(esi + 0x3cu) < 2u) { ecx = esp + 0xcu; goto L_next_mount_zone; }\n    /* 658f87: push   0x0 */\n', 1),
    ('part_0050.c',
     'void f_50db40(CPUR C) {\n',
     'void f_50db40(CPUR C) {\n    { extern int host_fx_shard_draw(uint32_t fx); if (host_fx_shard_draw(C->ecx)) { C->esp += 8; return; } }   /* c621 gen_patches.py: rain switch (rain.inc) */\n'),
    ('part_0065.c', '    /* 658f9d: call   0x47bad0 */\n', 'L_next_mount_zone:\n    /* 658f9d: call   0x47bad0 */\n', 1),
    ('part_008a.c', '    /* 8a58f4: movzx  eax,BYTE PTR [esi] */\n', '    while (R8(esi) < 2u) ++esi;\n    /* 8a58f4: movzx  eax,BYTE PTR [esi] */\n', 3),
    ('part_0065.c', '    /* 658d1f: push   0x1 */\n', '    if ((eax & 0xffu) < 2u) goto L_658e99;\n    /* 658d1f: push   0x1 */\n', 1),
    ('part_008a.c', '    /* 658d1f: push   0x1 */\n', '    if ((eax & 0xffu) < 2u) goto L_658e99;\n    /* 658d1f: push   0x1 */\n', 3),
    ('part_00d6.c', '    /* 658d1f: push   0x1 */\n', '    if ((eax & 0xffu) < 2u) goto L_658e99;\n    /* 658d1f: push   0x1 */\n', 1),
    # Keep the torso, arm and eye pitch calculations on the same adjusted blend.
    ('part_008b.c', '    /* 637e4e: fst    DWORD PTR [esp+0x10] */\n',
     '    { extern float host_torso_pitch_blend(float twist, float arm_share); L[7] = host_torso_pitch_blend(RF32(ebp + 0x198u), (float)L[7]); }\n    /* 637e4e: fst    DWORD PTR [esp+0x10] */\n', 2),
    # c631: gen parts already patched by c628 get the new call (host_slope_smooth now takes the CPU); -1 = any count
    ('part_005d.c', '    { extern void host_slope_smooth(uint32_t mech); host_slope_smooth(esi); }   /* c628 gen_patches.py */\n', '    { extern void host_slope_smooth(CPU *C, uint32_t mech); C->esp = esp; host_slope_smooth(C, esi); }   /* c628 / c631 gen_patches.py */\n', -1),
    ('part_005e.c', '    { extern void host_slope_smooth(uint32_t mech); host_slope_smooth(esi); }   /* c628 gen_patches.py */\n', '    { extern void host_slope_smooth(CPU *C, uint32_t mech); C->esp = esp; host_slope_smooth(C, esi); }   /* c628 / c631 gen_patches.py */\n', -1),
    # c628: slope pose smoothing - after the ground sampler stores LocalGroundPitch / LocalGroundRoll (+0x46c / +0x470; 0x5ddfe0 and
    # its lifted copy 0x5de090, and the airborne update 0x5e0820) host_slope_smooth (core.c) eases them over time.
    ('part_005d.c', '    WF32((uint32_t)(esi+0x470u), (float)L[6]);\n    (void)0;\n    /* 5de5db: pop    esi */\n',
     '    WF32((uint32_t)(esi+0x470u), (float)L[6]);\n    (void)0;\n    { extern void host_slope_smooth(CPU *C, uint32_t mech); C->esp = esp; host_slope_smooth(C, esi); }   /* c628 / c631 gen_patches.py */\n    /* 5de5db: pop    esi */\n', 2),
    ('part_005e.c', '    WF32((uint32_t)(esi+0x470u), (float)L[6]);\n    (void)0;\n    /* 5e0cad: fstp   st(0) */\n',
     '    WF32((uint32_t)(esi+0x470u), (float)L[6]);\n    (void)0;\n    { extern void host_slope_smooth(CPU *C, uint32_t mech); C->esp = esp; host_slope_smooth(C, esi); }   /* c628 / c631 gen_patches.py */\n    /* 5e0cad: fstp   st(0) */\n', 1),
]

def main(gen):
    for item in PATCHES:
        part, anchor, repl = item[:3]; want = item[3] if len(item) > 3 else 1   # c535: optional expected count (code copied into several lifted functions)
        p = os.path.join(gen, part); s = open(p, encoding='latin-1').read()
        if want == -1:                              # c631: optional migration, any count
            if anchor in s: s = s.replace(anchor, repl); open(p, 'w', encoding='latin-1').write(s); print('gen_patches: applied to', part)
            continue
        if repl in s: continue                      # already applied
        n = s.count(anchor)
        if n != want: sys.exit('gen_patches: anchor found %d times in %s: %r' % (n, part, anchor[:60]))
        s = s.replace(anchor, repl); open(p, 'w', encoding='latin-1').write(s)
        print('gen_patches: applied to', part)

if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'gen')
