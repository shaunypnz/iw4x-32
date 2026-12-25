#!/usr/bin/env python3
"""gen_x64_engine.py - the x64 engine tables of IW4x-32 (server side): what the DLL moves and rewrites in the
loaded iw4x_x64.exe so a dedicated server holds 32 players.

The x64 game image sizes its per-client tables for 18 slots and hard-codes the count where it walks or guards
them. There is no source to change, so the DLL (Components::IW4x32X64) does it in memory at start-up, before
the game runs a single frame:

  regions   arrays that grow: allocated anew (zeroed, inside rel32 reach of the image) and every instruction
            that addresses them - RIP-relative ([rip + disp32]) or image-relative ([reg + reg + rva32], the
            register holding the image base) - gets its displacement rewritten to the new array. The operand
            list is COLLECTED here from the image (every function .pdata names), not typed in, and each
            region's count is pinned: a different image or a missed form changes the count and the generator
            refuses.
  patches   instruction bytes: the slot count, the entity layout (body clones at PLAYERS + 4), loop bounds,
            dvar domains. Each row is the stock bytes and ours; the DLL refuses to start, naming the row, when
            the live bytes are neither. 'dual' rows are written back to stock while the server runs 18 slots
            or fewer, so a stock client sees the stock entity layout there.
  hooks     a jump into the DLL where one instruction cannot carry the change (a stack array of 18, an unrolled
            18-client loop, accessors without a bound). The row pins the bytes the hook replaces.

Every address belongs to ONE image: iw4x_x64.exe sha256 IMAGE_SHA256 below (the x64 image upstream r5423 and
later are built against). Nothing here is reused from x86 or from any other x64 build.

  python3 iw4x32/tools/gen_x64_engine.py [--exe PATH]      write src/Game/IW4x32X64Engine.hpp
  python3 iw4x32/tools/gen_x64_engine.py --check           the header on disk is what the image gives
  python3 iw4x32/tools/gen_x64_engine.py --self-test       planted bad rows must each be refused
"""
import argparse
import bisect
import hashlib
import json
import os
import struct
import sys

try:
    from capstone import Cs, CS_ARCH_X86, CS_MODE_64
    from capstone.x86 import X86_OP_MEM, X86_REG_RIP, X86_REG_INVALID
except ImportError:  # pragma: no cover
    sys.exit("gen_x64_engine: needs the capstone module (pip install capstone)")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
OUT = os.path.join(ROOT, "src", "Game", "IW4x32X64Engine.hpp")

IMAGE_SHA256 = "76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde"
IMAGE_NAMES = ("iw4x_x64.exe", "iw4x.exe")
IMAGE_BASE = 0x140000000

PLAYERS = 32
STOCK = 18
SPARE = 4
CLONES = 8
CLONE_BASE = PLAYERS + SPARE            # first body clone entity: 36 (stock 18)
NUM_ENT = CLONE_BASE + CLONES           # entities reserved for clients + spare + clones: 44 (stock 26)
GENTITY = 0x298                         # sizeof(gentity_s)
GCLIENT = 0x3678                        # sizeof(gclient_s)
CLIENT_S = 0xA67B0                      # sizeof(client_s)
CLIENTINFO = 0x548                      # sizeof(clientInfo_t)
BGS_CLIENTINFO = 0x931C8                # bgs_t::clientinfo[] - the LAST member of bgs_t; level follows it

# the client (cgame): one cg_s (no split screen on x64 MP). Its bgs_t (the client's BG state, the TLS bgs pointer)
# is a member and ends with clientinfo[18]; what follows clientinfo (the "tail") is the rest of cg_s.
CG = 0x140474820                        # cgArray[0]
CG_SIZE = 0x110B68                      # sizeof(cg_s)
CG_BGS = 0x76968                        # cg_s::bgs (bgs_t)
CG_TAIL = CG_BGS + BGS_CLIENTINFO + STOCK * CLIENTINFO   # 0x10FA40: first byte after bgs.clientinfo[18]
CG_EXTRA = (PLAYERS - STOCK) * CLIENTINFO               # the rows inserted there
CG_SCORES = 0x754B8                     # cg_s::scores[18] (score_t 0x38), moved out on its own
SCORE = 0x38
COMPASS_ACTOR = 0x3C
COMPASS_STOCK = STOCK + CLONES          # 26 actors: players + corpses
COMPASS_ACTORS = PLAYERS + CLONES       # 40
OVERHEAD_FADE = 12                      # { int lastSeenTime; int firstSeenTime; bool visible; }

# ---- regions ---------------------------------------------------------------------------------------------------
# name, stock address, stock size, new size, operands the image must have into [lo, lo + size), why.
# A region inside another one (cg_scores in cg) comes first: an address belongs to the first region holding it.
REGIONS = [
    ("cg_scores", CG + CG_SCORES, STOCK * SCORE, PLAYERS * SCORE, 10,
     "cg_s::scores[18] (CG_ParseScores): moved out of the moved cg_s on its own, grown to 32 rows"),
    ("cg", CG, CG_SIZE, CG_SIZE + CG_EXTRA, None,
     "cg_s: its bgs.clientinfo[18] grows to 32 rows in place, the tail after it moves up by 14 rows (SPLITS)"),
    ("compass_actors", 0x140467D90, COMPASS_STOCK * COMPASS_ACTOR, COMPASS_ACTORS * COMPASS_ACTOR, 24,
     "s_compassActors[26] = 18 players + 8 corpses -> 32 players + 8 corpses"),
    ("overhead_name_fade", 0x140469120, STOCK * OVERHEAD_FADE, PLAYERS * OVERHEAD_FADE, 8,
     "when each teammate's overhead name was last/first seen [18] (0x1400D1730, by client number, unchecked): clients "
     "18+ wrote over the head icon materials that follow it, and drawing one of those icons crashed the client"),
    ("ui_player_names", 0x1465CE974, STOCK * 0x20, PLAYERS * 0x20, 2,
     "sharedUiInfo.playerNames[18][32]: UI_BuildPlayerList fills one per named client up to sv_maxclients"),
    ("ui_player_client_nums", 0x1465CEDF4, STOCK * 4, PLAYERS * 4, 7,
     "sharedUiInfo.playerClientNums[18], filled alongside playerNames"),
    ("voice_decoders", 0x14678BEF0, STOCK * 8, PLAYERS * 8, 5,
     "the client's voice decoder per talker [18] (the server sends talkers up to 31, unchecked)"),
    ("voice_talk_time", 0x14678BF80, STOCK * 4, PLAYERS * 4, 7,
     "the time each talker last spoke [18] (scoreboard talking icon); right after the decoders"),
    ("voice_buf_pool", 0x1419F3990, (STOCK + 1) * 0x50, (PLAYERS + 1) * 0x50, 1,
     "voice buffers, a bump pool of 19 (one per decoder + 1) with no capacity check: 33; its bump pointer follows"),
    ("svs_clients", 0x14340CB10, STOCK * CLIENT_S, PLAYERS * CLIENT_S, 93,
     "serverStatic_t::clients[18] (svs.time/clientCount sit before it, svs.nextSnapshotEntities after it)"),
    ("g_clients", 0x1419B39D0, STOCK * GCLIENT, PLAYERS * GCLIENT, 2,
     "gclient_s g_clients[18]: level.clients points here (G_InitGame); ModelCache's array follows it"),
    ("level_bgs", 0x1417CBDC0, BGS_CLIENTINFO + STOCK * CLIENTINFO, BGS_CLIENTINFO + PLAYERS * CLIENTINFO, 40,
     "the server's bgs_t: clientinfo[18] is its last member and level_locals_t follows it, so the whole bgs moves"),
    ("sortedClients", 0x141864EA0 + 0x400, STOCK * 4, PLAYERS * 4, 7,
     "level_locals_t::sortedClients[18] (level + 0x400); spawnVar follows it"),
]

# split regions: (name -> stock offset) where the grown bytes are inserted; what follows moves up by them
SPLITS = {"cg": CG_TAIL}

# untracked register-relative operands into the moved cg_s: [reg + disp] whose register is a cg_s pointer the
# tracker cannot follow (a parameter, localClientNum * sizeof(cg_s) + cgArray) and whose disp lands where the
# layout changes (the tail, scores). Only cgame code passes a cg_s pointer around: an operand like that outside
# CG_CODE is refused. The count is pinned.
CG_CODE = (0x1400A0000, 0x1400EB000)
CG_REL_EXPECT = 7
# inner operands the tracker gets wrong, left alone (va -> why)
INNER_REVIEWED = {
    0x1400E6FD0: "r8 is &cg + 0x110A64 only on the path above the jmp; here [r13 + r8*8 + 0x1BBA4F8] = cmd_args",
}
INNER_EXPECT = 43     # tracked [reg + disp] from inside a moved region across a changed distance (collect_inner)

# operands into a region that another component of this DLL retargets itself: left alone here (va -> why).
# Weapon.cpp moves cg_s.altModePrimaries (cg + 0x7592C) out for the weapon limit and rewrites these three
# rip-relative references from their stock target; its cg-relative ones it rebases on Game::cgArray (the moved cg).
OWNED = {
    0x1400D6E1A: "Weapon.cpp: cg.altModePrimaries", 0x1400D9FF7: "Weapon.cpp: cg.altModePrimaries",
    0x1400F6B66: "Weapon.cpp: cg.altModePrimaries",
    # not ours at all: the END pointer of the array right before cg_s (a configstring-indexed pointer table,
    # 0x140474028.., CG_Init's loop `cmp rbx, rbp`), which happens to equal cgArray. Moved with cg_s, the loop ran
    # on into the configstrings until it faulted (2026-12-05, the first 32-player client run).
    0x1400D9CCA: "end of the table before cg_s (CG_Init loop bound), not cg_s itself",
}

# operands into a split region past its split that mean "row 18 of the grown array", not the moved tail: they keep
# the stock distance from the region's start (end 2 in the header). (va -> why)
NOSHIFT = {
    0x140109CB7: "party member copy loop: clientinfo[i] alongside PartyData members[18] (0xE0 each), "
                 "ends at &clientinfo[18] + 0x24 - it must stay 18 rows",
}

# `lea r, [rip -> a region's first byte]` compared with a stepping pointer soon after: the end of the array
# BEFORE the region (it must stay), or a base passed on. collect_start_ends refuses each one not reviewed here
# or in OWNED / SENTINELS. (va -> why it is the region itself)
START_REVIEWED = {
    0x1400A1A7D: "rcx = &cg passed to 0x1400DADE0; the later cmp is on another rcx",
    0x1400DBD30: "rcx = &cg passed to 0x1400DDD10; the cmp at 0x1400DBD7F is on a later rcx",
    0x1400DBD48: "rcx = &cg passed to 0x14009C7F0; the cmp at 0x1400DBD7F is on a later rcx",
    0x1402A8536: "rbx = &decoders[0], the loop's start",
}

# folded operands: [reg + disp] where reg holds ANOTHER global's address (collect_folded); pinned count
FOLDED_EXPECT = 9    # 10 until 2026-12-19: one was a string base carried across a jmp (track_bases)

# image-relative operands ([reg + reg + rva32] into a region) whose image-base register the tracker cannot follow
# (its `lea r, [rip -> 0x140000000]` is in another .pdata chunk of the function). Every such operand must be
# reviewed here: True = the register is the image base (the operand moves), False = it is not (the operand stays).
# An unreviewed one is refused - 2026-12-04 a "RVA" [r8 + r12 + 0x3E344BC] with r12 = &svs was moved and
# SV_BuildClientSnapshot read 0x60B34F0 past svs five minutes into a 32-player run.
RVA_SVS_COPY = "r12 = &svs 0x1422CC580 (the fault registers of that run): svs + 0x3E3xxxx is a later svs member"
RVA_CL_PARSE = "rsi/rdi = &cl (clientActive_t 0x1406CCCC0, a parameter): cl + 0x51B15C = cl.parseClients, not the RVA"
RVA_UI_R13 = ("r13 = lea [rip - 0x251bd1] = the image base (0x140251BCA, the function's jump-table base): "
              "cg tail + 0x110A0C, a 16-byte row per entry")
RVA_VOICE_R12 = ("r12 = lea [rip - 0x2a80df] = the image base (0x1402A80D8, the function's first block); the tracker "
                 "forgets it at the early `ret` the jne jumps over: decoders[talker] / talkTime[talker]")
RVA_REVIEWED = {
    0x1400FF822: (False, RVA_CL_PARSE), 0x1400FF8DA: (False, RVA_CL_PARSE), 0x1400FF8FA: (False, RVA_CL_PARSE),
    0x1400FF910: (False, RVA_CL_PARSE), 0x14010045F: (False, RVA_CL_PARSE), 0x140100589: (False, RVA_CL_PARSE),
    0x140100595: (False, RVA_CL_PARSE), 0x1401005A1: (False, RVA_CL_PARSE), 0x1401005AD: (False, RVA_CL_PARSE),
    0x1401005B9: (False, RVA_CL_PARSE), 0x1401005C5: (False, RVA_CL_PARSE), 0x1401005D1: (False, RVA_CL_PARSE),
    0x1401005DE: (False, RVA_CL_PARSE), 0x1401005EA: (False, RVA_CL_PARSE), 0x140100616: (False, RVA_CL_PARSE),
    0x140100681: (False, RVA_CL_PARSE), 0x140100753: (False, RVA_CL_PARSE), 0x14010075F: (False, RVA_CL_PARSE),
    0x14010076B: (False, RVA_CL_PARSE), 0x140100777: (False, RVA_CL_PARSE), 0x140100783: (False, RVA_CL_PARSE),
    0x14010078F: (False, RVA_CL_PARSE), 0x14010079B: (False, RVA_CL_PARSE), 0x1401007A8: (False, RVA_CL_PARSE),
    0x1401007B4: (False, RVA_CL_PARSE), 0x1401007D9: (False, RVA_CL_PARSE),
    0x1402A813D: (True, RVA_VOICE_R12), 0x1402A817B: (True, RVA_VOICE_R12),
    0x1402562B3: (True, RVA_UI_R13), 0x14025639E: (True, RVA_UI_R13), 0x140256484: (True, RVA_UI_R13),
    0x1401991C0: (True, "r14 = lea [rip - 0x199098] = the image base (0x140199091, the parent chunk): "
                        "level.sortedClients[rsi]"),
    0x14023DD22: (False, RVA_SVS_COPY), 0x14023DD34: (False, RVA_SVS_COPY), 0x14023DD46: (False, RVA_SVS_COPY),
    0x14023DD58: (False, RVA_SVS_COPY), 0x14023DD6A: (False, RVA_SVS_COPY), 0x14023DD7C: (False, RVA_SVS_COPY),
    0x14023DD8E: (False, RVA_SVS_COPY), 0x14023DDA0: (False, RVA_SVS_COPY), 0x14023DDB4: (False, RVA_SVS_COPY),
}

# end sentinels: an operand that points just PAST a region (one row past its end, plus a field) as a loop's end
# pointer. It moves with the region's END: new end + the same distance. (va, region name, distance past the end,
# why). Found by gen_x64_engine's sentinel scan (lea past the end, compared with a pointer stepping by a row).
SENTINELS = [
    (0x1402A854B, "voice_decoders", 0, "voice init: decoder creation loop ends at &decoders[18] (= &talkTime[0])"),
    (0x14019D36D, "level_bgs", 0x510, "G_InitGame: anim tree creation loop ends at &clientinfo[18].pXAnimTree"),
]

SENTINEL_VAS = {row[0] for row in SENTINELS}

# clamps: a read of a slot count by code whose own arrays keep 18 rows. The operand is pointed at an int the
# DLL keeps (inside the grown block, so in rel32 reach) holding min(count, 18). (va, the count's address, why)
LEVEL_MAXCLIENTS = 0x141864EA0 + 0x3C0
CLAMPS = [
    (0x14018920B, LEVEL_MAXCLIENTS, "G_AntiLag rewind: stack arrays of 18 (archive fills clients < 18 only)"),
    (0x1401892F9, LEVEL_MAXCLIENTS, "G_AntiLag rewind loop bound"),
    (0x140189369, LEVEL_MAXCLIENTS, "G_AntiLag restore: count"),
    (0x1401893E3, LEVEL_MAXCLIENTS, "G_AntiLag restore loop bound"),
    (0x140187F81, LEVEL_MAXCLIENTS, "bullet anti-lag rewind (0x140187F10): stack arrays of 18"),
    (0x140188126, LEVEL_MAXCLIENTS, "bullet anti-lag rewind loop bound"),
    (0x140188176, LEVEL_MAXCLIENTS, "bullet anti-lag restore (0x140188170): the caller's arrays of 18"),
    (0x1401881FB, LEVEL_MAXCLIENTS, "bullet anti-lag restore loop bound"),
]

# ---- patches ---------------------------------------------------------------------------------------------------
# (name, va, kind, stock value, our value, dual, why). kind: imm (the instruction's immediate), disp (its
# displacement) or raw (stock/ours are hex byte strings). The generator reads the instruction at va, checks the
# stock value is there and encodes ours in the same field width.
def _ent(n):
    return n * GENTITY


PATCHES = [
    # dvar domains: ui_maxclients/sv_maxclients are registered as a pair three times (com, server, game). The
    # first of each pair is renamed to sv_maxclients by Party.cpp and takes its max from its value (mov r9d, edx);
    # the second takes its max from the first's current value. Both defaults go to 32 (as on x86), the minimum
    # stays 1 (lea r8d, [rdx - (value - 1)]).
    ("dvar_maxclients_game_value_a", 0x14019DC6E, "imm", STOCK, PLAYERS, False, "maxclients pair (game): value/max"),
    ("dvar_maxclients_game_min_a", 0x14019DC98, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "maxclients pair (game): min 1"),
    ("dvar_maxclients_game_value_b", 0x14019DCA1, "imm", STOCK, PLAYERS, False, "sv_maxclients (game): value"),
    ("dvar_maxclients_game_min_b", 0x14019DCBE, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "sv_maxclients (game): min 1"),
    ("dvar_maxclients_host_value_a", 0x14023823A, "imm", STOCK, PLAYERS, False, "maxclients pair (host): value/max"),
    ("dvar_maxclients_host_min_a", 0x14023825F, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "maxclients pair (host): min 1"),
    ("dvar_maxclients_host_value_b", 0x140238268, "imm", STOCK, PLAYERS, False, "sv_maxclients (host): value"),
    ("dvar_maxclients_host_min_b", 0x140238285, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "sv_maxclients (host): min 1"),
    ("dvar_maxclients_init_value_a", 0x14023890D, "imm", STOCK, PLAYERS, False, "maxclients pair (init): value/max"),
    ("dvar_maxclients_init_min_a", 0x140238937, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "maxclients pair (init): min 1"),
    ("dvar_maxclients_init_value_b", 0x140238940, "imm", STOCK, PLAYERS, False, "sv_maxclients (init): value"),
    ("dvar_maxclients_init_min_b", 0x14023895D, "disp", -(STOCK - 1), -(PLAYERS - 1), False, "sv_maxclients (init): min 1"),

    # g_clients grew: its byte size
    ("g_clients_memset", 0x14019D481, "imm", STOCK * GCLIENT, PLAYERS * GCLIENT, False, "G_InitGame memset(g_clients)"),
    ("g_clients_byte_bound", 0x140163769, "imm", STOCK * GCLIENT, PLAYERS * GCLIENT, False, "archive: pointer inside level.clients[] bound"),

    # entity layout: clients 0..31, spare 32..35, body clones 36..43 (stock: clients 0..17, clones 18..25)
    ("layout_num_entities_level", 0x14019D4CD, "imm", STOCK + CLONES, NUM_ENT, True, "G_InitGame: level.num_entities = 26"),
    ("layout_num_entities_locate", 0x14019D4E1, "imm", STOCK + CLONES, NUM_ENT, True, "G_InitGame: SV_LocateGameData(.., 26, ..)"),
    ("layout_free_reserved", 0x1401AB77A, "imm", _ent(STOCK + CLONES), _ent(NUM_ENT), True, "G_FreeEntity: entities below 26 are never freed"),
    ("layout_free_reserved_2", 0x1401AC6BA, "imm", _ent(STOCK + CLONES), _ent(NUM_ENT), True, "G_FreeEntity path 2: entities below 26 are never freed"),
    ("layout_body_clone", 0x1401AC550, "disp", STOCK, CLONE_BASE, True, "body clone entity = 18 + level.currentPlayerClone"),
    ("layout_free_client_loop", 0x1401ABB0E, "imm", _ent(STOCK), _ent(PLAYERS), True, "G_FreeEntity: client loop end &g_entities[18]"),
    ("layout_missile_player_1", 0x14016FC6D, "imm", STOCK, PLAYERS, True, "missile trace: hit entity < 18 is a player"),
    ("layout_missile_player_2", 0x1401700A0, "imm", STOCK, PLAYERS, True, "missile trace: hit entity < 18 is a player"),
    ("layout_missile_player_3", 0x14017032A, "imm", STOCK, PLAYERS, True, "missile trace: hit entity < 18 is a player"),
    ("layout_pmove_player", 0x140095F5B, "imm", STOCK, PLAYERS, True, "pmove trace: hit entity < 18 is a player"),
    ("layout_showtoplayer", 0x1401A36D3, "imm", STOCK, PLAYERS, True, "GScr showToPlayer: entity < 18 is a player"),
    ("layout_snapshot_players", 0x14023D737, "imm", STOCK, PLAYERS, True, "snapshot: entities from 18 up are not players"),

    # script / client-number bounds (dual: in the stock layout entities 18+ are not clients)
    ("bound_scr_spectate_client", 0x1401639C9, "imm", STOCK, PLAYERS, True, "client field setter: clientnum + 1 <= 18"),
    ("bound_scr_clientnum_le", 0x14017EFC0, "imm", STOCK, PLAYERS, True, "GSC builtin: clientnum <= 18"),
    ("bound_scr_clientnum_lt", 0x140198C6D, "imm", STOCK - 1, PLAYERS - 1, True, "GSC builtin: clientnum <= 17"),
    ("bound_spectator_client", 0x14019581B, "imm", STOCK - 1, PLAYERS - 1, True, "follow/spectate target clientnum <= 17"),
    ("bound_scr_isclientnum", 0x1401A4B5D, "imm", STOCK - 1, PLAYERS - 1, True, "GSC builtin: argument <= 17"),

    # bounds over arrays that are now 32 rows in every layout
    ("bound_archive_gclient_write", 0x14018CEE4, "imm", STOCK, PLAYERS, False, "archive: gclient index + 1 <= 18"),
    ("bound_archive_gclient_read", 0x14018D293, "imm", STOCK, PLAYERS, False, "archive: gclient index <= 18"),
    ("bound_bg_clientinfo", 0x140090814, "imm", STOCK, PLAYERS, False, "BG: clientinfo[clientNum] only for clientNum < 18"),
    ("loop_bgs_clientinfo_free", 0x14019CBB9, "imm", STOCK, PLAYERS, False, "free each clientinfo's anim tree: 18 rows"),
    ("loop_bgs_clientinfo_shutdown", 0x14019F462, "imm", STOCK, PLAYERS, False, "ShutdownGame: each clientinfo's anim tree: 18 rows"),
    ("loop_gclients_session", 0x1401A5731, "imm", STOCK, PLAYERS, False, "for each level.clients[18] connected: .."),
    ("loop_nonpvs_players", 0x140196BC9, "imm", STOCK, PLAYERS, False, "G_GetNonPVSPlayerInfo: 18 players"),
    # (n % 18) by a multiply -> (n & 31): mov eax,0x38e38e39 / imul ecx / sar edx,2 / mov eax,edx / shr eax,0x1f /
    # add edx,eax / lea eax,[rdx+rdx*8] / add eax,eax / sub ecx,eax  ->  and ecx,0x1f + nops. n is never negative.
    ("loop_nonpvs_players_modulo", 0x140196B64, "raw",
     "b8398ee338f7e9c1fa028bc2c1e81f03d08d04d203c02bc8",
     "83e11f" + "0f1f8000000000" * 3, False,
     "G_GetNonPVSPlayerInfo: (start + i) % 18 -> % 32"),

    # host migration: per-client tables of 18 (0x14650B7D0..) - a server with more slots never migrates (as x86)
    ("migration_never_start", 0x14023CD50, "raw", "40534883ec", "jmp:0x14023AEF0", True,
     "SV_MigrationStart: go straight to its 'cannot migrate' path"),
    ("migration_ignore_packets", 0x14023CC60, "raw", "48895c2408", "33c0c39090", True,
     "migration packet dispatcher (mrate/mack/mhack/..): not a migration packet"),
]

# ---- client (cgame) patches -------------------------------------------------------------------------------------
SNAP_ENTITIES = 0x300                   # snapshot_t::entities[768] (entityState_s 0x100) at snapshot + 0x3130
SNAP_CLIENTS_AT = 0x33130               # snapshot_t::clients[18] (clientState_s 0x7C) right after them
CLIENTSTATE = 0x7C
# 32 clientStates fit where 18 were by giving up the last 7 entity slots: clients start at 0x3130 + 761 * 0x100
SNAP_ENTITIES_OURS = SNAP_ENTITIES - -(-(PLAYERS - STOCK) * CLIENTSTATE // 0x100)
SNAP_CLIENTS_OURS = 0x3130 + SNAP_ENTITIES_OURS * 0x100
assert SNAP_CLIENTS_OURS + PLAYERS * CLIENTSTATE <= SNAP_CLIENTS_AT + STOCK * CLIENTSTATE
CG_ENTITY = 0x220                       # sizeof(cgEntity_s)

PATCHES += [
    # cg_s grew by the inserted clientinfo rows: its byte size, and a tail offset built in a register
    ("cg_memset_init", 0x1400D64B4, "imm", CG_SIZE, CG_SIZE + CG_EXTRA, False, "CG_Init: memset(cg, 0, sizeof(cg_s))"),
    ("cg_memset_clear", 0x1400DA2B6, "imm", CG_SIZE, CG_SIZE + CG_EXTRA, False, "memset(cg, 0, sizeof(cg_s))"),
    ("cg_tail_offset", 0x1400BF907, "imm", 0x10FB30, 0x10FB30 + CG_EXTRA, False, "add rbx, cg tail + 0xF0 (rbx = &cg)"),
    # the grenade marker's material: &cg->hudGrenades[n].material built as (n + 0xB5A1) * 24, which hides the tail
    # offset 0x110718 from the operand scan. Unmoved, every marker wrote its material pointer 0x49F0 short, over
    # other cg_s fields, and the marker drew the default checker (RX 9070, 2026-12-25). 24 does not divide the move.
    ("cg_grenade_material", 0x1400A8336, "raw", "4805a1b50000" "488d0440" "488914c3",
     "488d0440" "488994c3" + struct.pack("<i", 0x110718 + CG_EXTRA).hex() + "6690", False,
     "cg_s::hudGrenades[n].material = rdx: lea rax, [rax+rax*2]; mov [rbx+rax*8+tail], rdx; nop"),

    # the snapshot the cgame reads: 32 clientStates (CL_GetSnapshot copies them, the cgame reads them)
    ("snap_entities_cap_cmp", 0x1400F4905, "imm", SNAP_ENTITIES, SNAP_ENTITIES_OURS, False, "CL_GetSnapshot: numEntities > 768"),
    ("snap_entities_cap_set", 0x1400F492F, "imm", SNAP_ENTITIES, SNAP_ENTITIES_OURS, False, "CL_GetSnapshot: numEntities = 768"),
    ("snap_clients_cap", 0x1400F4A9D, "imm", STOCK, PLAYERS, False, "CL_GetSnapshot: numClients capped at 18"),
    ("snap_clients_copy", 0x1400F4AB8, "disp", SNAP_CLIENTS_AT, SNAP_CLIENTS_OURS, False, "CL_GetSnapshot: &snap->clients[0]"),
    ("snap_clients_process", 0x1400E9A93, "disp", SNAP_CLIENTS_AT, SNAP_CLIENTS_OURS, False, "CG snapshot: &snap->clients[0] -> clientinfo"),
    ("snap_clients_process_2", 0x1400EA14D, "disp", SNAP_CLIENTS_AT, SNAP_CLIENTS_OURS, False, "CG snapshot: &snap->clients[0]"),
    ("snap_clients_read_1", 0x1400EA904, "disp", SNAP_CLIENTS_AT, SNAP_CLIENTS_OURS, False, "CG: snap->clients[i].clientIndex"),
    ("snap_clients_read_2", 0x1400EA947, "disp", SNAP_CLIENTS_AT, SNAP_CLIENTS_OURS, False, "CG: snap->clients[i].clientIndex"),

    # client numbers bounded by 17/18 in front of an array that has 32 rows now (every layout)
    ("cl_gamestate_clientnum", 0x140100117, "imm", STOCK - 1, PLAYERS - 1, False, "CL_ParseGamestate: clientNum <= 17"),
    ("cl_snapshot_clientnum", 0x140100529, "imm", STOCK - 1, PLAYERS - 1, False, "CL_ParseSnapshot: client number <= 17 (else drop)"),
    ("cg_obituary_target", 0x1400AF094, "imm", STOCK - 1, PLAYERS - 1, False, "CG_Obituary: target <= 17 (else Com_Error)"),
    ("cg_obituary_attacker", 0x1400AF104, "imm", STOCK - 1, PLAYERS - 1, False, "CG_Obituary: attacker <= 17 has a clientinfo"),
    ("cg_event_clientnum", 0x1400ACFFC, "imm", STOCK - 1, PLAYERS - 1, False, "cg: clientNum clamped to <= 17 before clientinfo[]"),
    ("cg_clientinfo_bound", 0x1400B1B7F, "imm", STOCK - 1, PLAYERS - 1, False, "cg: clientinfo[n] for n <= 17"),
    ("cg_crosshair_owner", 0x1400D22BD, "imm", STOCK, PLAYERS - 1, False, "cg: clientinfo[n] for n <= 18 (jg) -> n <= 31"),
    ("cg_clientinfo_bound_2", 0x1400D516D, "imm", STOCK - 1, PLAYERS - 1, False, "cg: clientinfo[clientNum] fields for clientNum <= 17"),
    ("cg_scores_clientnum", 0x1400E8482, "imm", STOCK - 1, PLAYERS - 1, False, "CG_ParseScores: score row clientNum <= 17"),
    ("cg_scores_count", 0x1400E8338, "imm", STOCK, PLAYERS, False, "scores: numScores capped at 18"),
    ("cg_scores_memset", 0x1400E840A, "imm", STOCK * SCORE, PLAYERS * SCORE, False, "CG_ParseScores: memset(scores)"),
    ("cg_scores_memset_2", 0x1400E78C0, "imm", STOCK * SCORE, PLAYERS * SCORE, False, "memset(scores)"),
    ("voice_decoder_loop_1", 0x1402A860C, "imm", STOCK, PLAYERS, False, "voice: for each of 18 decoders"),
    ("voice_decoder_loop_2", 0x1402A8651, "imm", STOCK, PLAYERS, False, "voice shutdown: for each of 18 decoders"),
    ("cg_clientinfo_anim_free", 0x1400DA24C, "imm", STOCK, PLAYERS, False, "free each clientinfo[i].pXAnimTree: 18 rows"),

    ("overhead_name_fade_memset", 0x1400D0D49, "imm", STOCK * OVERHEAD_FADE, PLAYERS * OVERHEAD_FADE, False, "memset(overhead name fade)"),

    # the compass actor table: players 0..31, corpses 32..39 (the client's own table, every layout)
    ("compass_memset", 0x1400CCDAD, "imm", COMPASS_STOCK * COMPASS_ACTOR, COMPASS_ACTORS * COMPASS_ACTOR, False, "compass: memset(actors)"),
    ("compass_loop_all_1", 0x1400B3EC4, "imm", COMPASS_STOCK, COMPASS_ACTORS, False, "compass: for each of 26 actors"),
    ("compass_loop_all_2", 0x1400B4B7B, "imm", COMPASS_STOCK, COMPASS_ACTORS, False, "compass: for each of 26 actors"),
    ("compass_loop_players_1", 0x1400CD16A, "imm", STOCK, PLAYERS, False, "compass: for each of 18 player actors"),
    ("compass_loop_players_2", 0x1400CDB57, "imm", STOCK, PLAYERS, False, "compass: for each of 18 players (actor + clientinfo)"),
    ("compass_corpse_actor", 0x1400CE9C1, "disp", STOCK, PLAYERS, False, "compass: corpse actor = 18 + corpse slot"),
    ("compass_player_actor_1", 0x1400CEA60, "imm", STOCK, PLAYERS, False, "compass: actor < 18 is a player"),
    ("compass_player_actor_2", 0x1400CEAF9, "imm", STOCK, PLAYERS, False, "compass: actor < 18 is a player"),
] + [("compass_stride_%x" % va, va, "imm", COMPASS_STOCK * COMPASS_ACTOR, COMPASS_ACTORS * COMPASS_ACTOR, False,
      "compass: localClientNum * sizeof(actors[26])")
     for va in (0x1400B3EB1, 0x1400B4B6D, 0x1400B5330, 0x1400CD153, 0x1400CD604, 0x1400CE991, 0x1400D004B)] + [
    ("compass_stride_n_%x" % va, va, "imm", COMPASS_STOCK, COMPASS_ACTORS, False, "compass: localClientNum * 26 + actor")
     for va in (0x1400CCF47, 0x1400CEA12, 0x1400CEBA6)] + [

    # entity layout on the client (dual: back to stock on a server without iw4x32): players < 32, corpses 36..43
    ("cl_layout_player_1", 0x1400C1B08, "imm", STOCK, PLAYERS, True, "cg: entnum < 18 is a player (cmovl)"),
    ("cl_layout_eye_1", 0x1400C21B3, "imm", STOCK, PLAYERS, True, "cg entity eye position: entnum < 18 adds view height"),
    ("cl_layout_eye_2", 0x1400C22BE, "imm", STOCK, PLAYERS, True, "cg entity eye position: entnum < 18 adds view height"),
    ("cl_layout_compass_player", 0x1400CE912, "imm", STOCK, PLAYERS, True, "compass: snapshot entity < 18 is a player"),
    ("cl_layout_crosshair_hit", 0x1400D25D2, "imm", STOCK, PLAYERS, True, "cg crosshair trace: hit entity < 18 is a player"),
    ("cl_layout_event_player", 0x1400D32D9, "imm", STOCK, PLAYERS, True, "cg event: entity < 18 is a player"),
    ("cl_layout_owner_player", 0x1400CEFDD, "imm", STOCK - 1, PLAYERS - 1, True, "cg: entity's client number <= 17"),
    ("cl_layout_other_player", 0x1400E01F5, "imm", STOCK, PLAYERS, True, "cg: referenced entity < 18 is a player (skip)"),
    # NOT layout: 0x1400C301A / 0x1400D2BA6 compare eType with ET_EVENTS (18), 0x1400ACF51 / 0x1400ACEB9 make
    # the event number from eType - 18, 0x14008A3E0 picks a name table by index < 18
    ("cl_layout_corpse_1", 0x1400D3418, "imm", STOCK, CLONE_BASE, True, "corpseinfo[entnum - 18]"),
    ("cl_layout_corpse_2", 0x1400DF9A4, "disp", -STOCK, -CLONE_BASE, True, "corpseinfo[entnum - 18]"),
    ("cl_layout_corpse_3", 0x1400EA5A5, "imm", STOCK, CLONE_BASE, True, "corpseinfo[entnum - 18] (ET_PLAYER_CORPSE)"),
    ("cl_layout_corpse_4", 0x1400EADB4, "imm", STOCK, CLONE_BASE, True, "corpseinfo[entnum - 18]"),
    ("cl_layout_body_clone_1", 0x1400B90EA, "disp", 0x4E5EEF, 0x4E5EEF + (CLONE_BASE - STOCK) * CG_ENTITY, True,
     "cg: own body clone &cg_entities[18] (+ idx)"),
    ("cl_layout_body_clone_2", 0x1400B9E85, "disp", 0x4E5154, 0x4E5154 + (CLONE_BASE - STOCK) * CG_ENTITY, True,
     "cg: own body clone &cg_entities[18] (+ idx)"),
]

# ---- hooks -----------------------------------------------------------------------------------------------------
# (name, va, stock bytes the hook replaces, why). The component installs them; the generator pins the bytes.
HOOKS = [
    ("free_entity_client_refs", 0x1401AB864, "803d", "G_FreeEntity: unrolled 18-client groundEntity reset -> loop over the layout's clients"),
    ("needsnapshot_clear", 0x1402400DA, "488d4c2428", "SV_SendClientMessages: memset(needsSnapshot[18] on the stack) -> global[32]"),
    ("needsnapshot_set", 0x140240205, "c644342801", "SV_SendClientMessages: needsSnapshot[i] = 1 -> global"),
    ("needsnapshot_test", 0x140240428, "807c042800", "SV_SendClientMessages: needsSnapshot[i] test -> global"),
    ("session_xuid_for_slot", 0x140242010, "4863c2486bd038", "Session_GetXuidForSlot: users[slot] with slot < 18 only"),
    ("session_slot_active", 0x140242320, "4863c2486bd0380fb6840a38020000c3", "Session user slot active: users[slot] with slot < 18 only"),
    ("session_slot_state2", 0x140241610, "4863c2486bd038", "Session user slot state == 2: users[slot] with slot < 18 only"),
    ("net_stats_client", 0x1402414B0, "48895c2408", "per-client net stats [18] at 0x14650BD80: clients < 18 only"),
    # the server hands client numbers to the lobby party (PartyData members[18], 0xE0 each): guarded at the call
    ("party_member_value_1", 0x140235159, "call:0x14010A3E0", "party member field +0x1B0 for a client: < 18 only"),
    ("party_member_value_2", 0x14023633B, "call:0x14010A3E0", "party member field +0x1B0 for a client: < 18 only"),
    ("party_member_score", 0x14023AF7E, "call:0x140111C20", "per-client loop writes party member score: < 18 only"),
    ("party_member_address", 0x14023803B, "call:0x140109DC0", "party member address for a client: < 18 only"),
    ("party_member_set", 0x140236EE6, "call:0x140112B00", "userinfo -> party member field: < 18 only"),
    ("party_remove_member_1", 0x14023800A, "call:0x140110F70", "PartyHost_RemoveMember(client): < 18 only"),
    ("party_remove_member_2", 0x140238180, "call:0x140110F70", "PartyHost_RemoveMember(client): < 18 only"),
    ("party_remove_member_3", 0x14023A935, "call:0x140110F70", "PartyHost_RemoveMember(client): < 18 only"),
    ("party_remove_member_4", 0x14023C022, "call:0x140110F70", "PartyHost_RemoveMember(client): < 18 only"),
]


# ---- the image ---------------------------------------------------------------------------------------------
class Image:
    def __init__(self, path):
        self.path = path
        self.data = open(path, "rb").read()
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        if self.data[:2] != b"MZ":
            raise ValueError("not a PE image")
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("not a PE image")
        nsec = struct.unpack_from("<H", self.data, pe + 6)[0]
        optsize = struct.unpack_from("<H", self.data, pe + 20)[0]
        opt = pe + 24
        if struct.unpack_from("<H", self.data, opt)[0] != 0x20B:
            raise ValueError("not a PE32+ image")
        self.base = struct.unpack_from("<Q", self.data, opt + 24)[0]
        self.dirs = [struct.unpack_from("<II", self.data, opt + 112 + 8 * i) for i in range(16)]
        self.sections = []
        for i in range(nsec):
            o = opt + optsize + 40 * i
            name = self.data[o:o + 8].rstrip(b"\0").decode("latin1")
            vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", self.data, o + 8)
            self.sections.append((name, va, vsize, rawptr, rawsize))

    def read(self, va, n):
        rva = va - self.base
        for name, sva, vsize, rawptr, rawsize in self.sections:
            if sva <= rva < sva + max(vsize, rawsize):
                off = rva - sva
                if off + n > rawsize:
                    return None
                return self.data[rawptr + off:rawptr + off + n]
        return None

    def functions(self):
        rva, size = self.dirs[3]
        d = self.read(self.base + rva, size)
        out = set()
        for i in range(0, len(d) - 11, 12):
            b, e, _ = struct.unpack_from("<III", d, i)
            if b:
                out.add((self.base + b, self.base + e))
        return sorted(out)

    def relocs(self):
        """every DIR64 base relocation: the absolute pointers the image carries"""
        rva, size = self.dirs[5]
        d = self.read(self.base + rva, size) or b""
        out, p = [], 0
        while p + 8 <= len(d):
            page, blk = struct.unpack_from("<II", d, p)
            if blk < 8:
                break
            for k in range(p + 8, p + blk, 2):
                e = struct.unpack_from("<H", d, k)[0]
                if e >> 12 == 10:
                    out.append(self.base + page + (e & 0xFFF))
            p += blk
        return out


def candidates(exe_arg):
    if exe_arg:
        return [exe_arg]
    out = []
    if os.environ.get("IW4X32_X64_EXE"):
        out.append(os.environ["IW4X32_X64_EXE"])
    site_path = os.environ.get("IW4X32_SITE") or os.path.expanduser(os.path.join("~", ".config", "iw4x32", "site.json"))
    try:
        site = json.load(open(site_path, encoding="utf-8"))
    except (OSError, ValueError):
        site = {}
    if isinstance(site.get("x64_exe"), str):
        out.append(os.path.expanduser(site["x64_exe"]))
    for name in IMAGE_NAMES:
        out.append(os.path.join(ROOT, "..", "IW4x-32", "upstream", "x64", name))
    return [p for p in out if os.path.isfile(p)]


def find_image(exe_arg):
    seen = []
    for path in candidates(exe_arg):
        img = Image(path)
        if img.sha256 == IMAGE_SHA256:
            return img
        seen.append("%s (sha256 %s)" % (path, img.sha256))
    sys.exit("gen_x64_engine: no iw4x_x64.exe with sha256 %s (--exe, $IW4X32_X64_EXE, site config x64_exe, "
             "../IW4x-32/upstream/x64/); seen: %s" % (IMAGE_SHA256, "; ".join(seen) or "none"))


_DISASM = {}


def disassemble(img):
    if img.sha256 in _DISASM:
        return _DISASM[img.sha256]
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.detail = True
    out = []
    funcs = img.functions()
    for b, e in funcs:
        code = img.read(b, e - b)
        if code:
            out.extend(md.disasm(code, b))
    # leaf functions have no .pdata entry (SV_GameSendServerCommand is one): sweep the gaps between the listed
    # functions too, from each run of code after the int3 / nop padding, until the next listed function
    text = [sec for sec in img.sections if sec[0] == ".text"][0]
    lo, hi = img.base + text[1], img.base + text[1] + text[2]
    starts = [b for b, e in funcs]
    edges = [(lo, starts[0])] + [(funcs[i][1], funcs[i + 1][0]) for i in range(len(funcs) - 1)] + [(funcs[-1][1], hi)]
    for a, b in edges:
        while a < b:
            code = img.read(a, b - a) or b""
            k = 0
            while k < len(code) and code[k] in (0xCC, 0x90):
                k += 1
            if k >= len(code):
                break
            a += k
            got = list(md.disasm(img.read(a, b - a), a))
            if not got:
                a += 1
                continue
            for ins in got:
                if ins.mnemonic == "int3":
                    break
                out.append(ins)
            a = ins.address + ins.size if ins.mnemonic != "int3" else ins.address
            if ins.mnemonic != "int3":
                break
    out.sort(key=lambda i: i.address)
    _DISASM[img.sha256] = out
    return out


def one(img, va):
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.detail = True
    code = img.read(va, 16)
    ins = next(md.disasm(code, va), None) if code else None
    if ins is None:
        raise ValueError("%#x: no instruction decodes there" % va)
    return ins


# ---- building the tables -----------------------------------------------------------------------------------
def region_of(regions, a):
    """the first region holding address a (an inner region wins over the one around it), or None"""
    for i, (name, lo, size, new, expect, why) in enumerate(regions):
        if lo <= a < lo + size:
            return i
    return None


def mapped(regions, a):
    """where stock address a lives after the move, in a model layout (each region far from the others), or a
    itself outside every region. A split region inserts its grown bytes at SPLITS[name]."""
    i = region_of(regions, a)
    if i is None:
        return a
    name, lo, size, new, expect, why = regions[i]
    off = a - lo
    if name in SPLITS and off >= SPLITS[name]:
        off += new - size
    return (1 << 40) * (i + 1) + off


def disp32_at(ins, disp):
    """the instruction carries disp as 4 bytes at its disp_offset (capstone misreports disp_size for some
    66-prefixed SSE forms such as movd xmm, [rip + d])"""
    b = bytes(ins.bytes)
    at = ins.disp_offset
    return 0 < at and at + 4 <= len(b) and struct.unpack_from("<i", b, at)[0] == disp


def collect_operands(img, insns, regions, bad):
    """every RIP-relative or image-relative operand into a region: (va, len, disp_at, rip, region, stock disp)"""
    bounds = [(lo, lo + size, i) for i, (name, lo, size, new, expect, why) in enumerate(regions)]
    out = []
    owned = set()
    for ins, base in track_bases(img, insns):
        for op in ins.operands:
            if op.type != X86_OP_MEM:
                continue
            m = op.mem
            if m.base == X86_REG_RIP:
                target, rip = ins.address + ins.size + m.disp, 1
            elif m.disp > 0x10000 and (m.base != X86_REG_INVALID or m.index != X86_REG_INVALID):
                # IW4x-32: image-relative only when no register of the operand is known to hold ANOTHER global.
                # `lea r12, [rip -> svs]` then `[r8 + r12 + 0x3E344BC]` is svs + 0x3E344BC, not the RVA 0x3E344BC
                # (which lands in stock svs.clients): moving it sent SV_BuildClientSnapshot's copy 0x60B34F0 past
                # svs, a fault 5 minutes into a 32-player run. A folded operand that does reach a region is
                # collect_folded's.
                if any(r in base and base[r] != img.base for r in (m.base, m.index)):
                    continue
                target, rip = img.base + m.disp, 0
                proven = any(base.get(r) == img.base for r in (m.base, m.index))
                if not proven and any(lo <= target < hi for lo, hi, _ in bounds):
                    if ins.address not in RVA_REVIEWED:
                        bad.append("%#x (%s %s): image-relative operand into a region, but no register is known "
                                   "to hold the image base - review it in RVA_REVIEWED"
                                   % (ins.address, ins.mnemonic, ins.op_str))
                        continue
                    if not RVA_REVIEWED[ins.address][0]:
                        continue
            else:
                continue
            i = region_of(regions, target)
            if i is not None and ins.address in SENTINEL_VAS:
                continue                                # collect_sentinels' (an end pointer = the next region's start)
            if i is not None and ins.address in OWNED:
                owned.add(ins.address)
                continue
            if i is not None:
                if not disp32_at(ins, m.disp):
                    raise ValueError("%#x: operand into %s has a %d-byte displacement"
                                     % (ins.address, regions[i][0], ins.disp_size))
                out.append((ins.address, ins.size, ins.disp_offset, rip, i, m.disp))
    for va in sorted(set(OWNED) - owned):
        bad.append("%#x (OWNED: %s): no operand into a region there" % (va, OWNED[va]))
    return out


def collect_inner(img, insns, regions, bad):
    """register-relative operands whose register holds an address INSIDE a moved region, where the move changes
    the distance to the target: [reg + disp] from cg_s into its tail (moved up by the grown rows) or into
    cg_s.scores (moved out on its own). The register follows the move (its lea is an operand), so disp becomes
    mapped(base + disp) - mapped(base). Tracked registers (lea r, [rip -> base]) and untracked cg_s pointers
    (CG_CODE, see CG_REL_EXPECT). (va, len, disp_at, region, stock disp, base address, untracked)"""
    from capstone.x86 import X86_REG_RSP, X86_REG_RBP
    out = []
    cg = [r[0] for r in regions].index("cg") if "cg" in [r[0] for r in regions] else None
    for ins, base in track_bases(img, insns):
        for op in ins.operands:
            if op.type != X86_OP_MEM or op.mem.base in (X86_REG_RIP, X86_REG_INVALID):
                continue
            m = op.mem
            tracked = [r for r in (m.base, m.index) if r in base and base[r] != img.base]
            if len(tracked) == 1:
                b0 = base[tracked[0]]
                if region_of(regions, b0) is None:
                    continue                            # collect_folded's
                untracked = False
            elif not tracked and cg is not None and m.base not in (X86_REG_RSP, X86_REG_RBP):
                b0 = regions[cg][1]                     # a cg_s pointer the tracker cannot see
                if not (0 < m.disp < regions[cg][2]):
                    continue
                untracked = True
            else:
                continue
            t = b0 + m.disp
            if mapped(regions, t) - mapped(regions, b0) == m.disp:
                continue
            if region_of(regions, t) is None:
                # from inside a moved region to outside every region: the tracker followed a register past a
                # jump target it cannot see (1400E6FD0: r8 = &cg tail on one path, [r13 + r8*8 + cmd_args])
                if ins.address not in INNER_REVIEWED:
                    bad.append("%#x (%s %s): [reg + %#x] from inside a region (%#x) to outside every region - "
                               "review it in INNER_REVIEWED" % (ins.address, ins.mnemonic, ins.op_str, m.disp, b0))
                continue
            if untracked:
                if any(base.get(r) == img.base for r in (m.base, m.index)):
                    continue                            # image-relative: collect_operands'
                if not (CG_CODE[0] <= ins.address < CG_CODE[1]):
                    bad.append("%#x (%s %s): [reg + %#x] would be cg_s + %#x if reg were a cg_s pointer, but it is "
                               "outside the cgame code - review it" % (ins.address, ins.mnemonic, ins.op_str,
                                                                        m.disp, m.disp))
                    continue
            if not disp32_at(ins, m.disp):
                bad.append("%#x: inner operand with a %d-byte displacement" % (ins.address, ins.disp_size))
                continue
            out.append((ins.address, ins.size, ins.disp_offset, region_of(regions, t), m.disp, b0, untracked))
    return out


_FULL = {}


def full_reg(ins, r):
    """the 64-bit register a (sub-)register belongs to: a write to r14d or ax forgets what r14 / rax held"""
    if r in _FULL:
        return _FULL[r]
    import capstone.x86 as X
    name = ins.reg_name(r) or ""
    legacy = {"a": "rax", "b": "rbx", "c": "rcx", "d": "rdx"}
    full = name
    if name.startswith("r") and name[1:2].isdigit():
        full = name.rstrip("dwb")
    elif len(name) == 3 and name[0] == "e":
        full = "r" + name[1:]
    elif name in ("ax", "bx", "cx", "dx", "al", "bl", "cl", "dl", "ah", "bh", "ch", "dh"):
        full = legacy[name[0]]
    elif name in ("si", "di", "bp", "sp", "sil", "dil", "bpl", "spl"):
        full = "r" + name[:2]
    _FULL[r] = getattr(X, "X86_REG_" + full.upper(), r)
    return _FULL[r]


def track_bases(img, insns):
    """(ins, bases) for every instruction, bases = {register: the global address it holds} as the instruction
    reads them: `lea r, [rip + A]` sets one, copies (mov rD, rS / lea rD, [rS + rI] / add rB, rI) keep it,
    any other write, a call (volatile registers), ret/int3 or a gap in the code forgets it."""
    from capstone.x86 import X86_OP_REG
    funcs = img.functions()
    starts = [b for b, e in funcs]
    base = {}
    set_at = {}                                          # register -> address of the instruction that set its base
    block = None                                         # first address of the straight-line block we are in
    prev_end = None
    prev_jump = None                                     # the previous instruction's mnemonic, when it was a jump
    for ins in insns:
        i = bisect.bisect_right(starts, ins.address) - 1
        fn = funcs[i][0] if i >= 0 and ins.address < funcs[i][1] else None
        if prev_end is not None and ins.address != prev_end:
            base = {}                                    # not straight-line code from the previous instruction
        elif prev_jump == "jmp":
            # IW4x-32: right after an unconditional jmp the code is reached only through some other branch, so what
            # the jumping block itself put in a register does not hold here (what earlier blocks set still does: the
            # image-base registers of RVA_REVIEWED are set well before). 2026-12-19: `lea r8, [rip -> "%s_Spectator"]
            # / jmp` and then a branch target whose r8 is cg_s made 0x1400A7D32 ([rcx + r8 + 0x109B4C], clientinfo
            # team) a "folded" operand on the string: its displacement was rewritten past cg_s, and every x64 client
            # crashed the moment it joined a team (the team colour lookup read 0x15261612C).
            # The image base is the one value kept: a function sets it once and its loops jump around it (0x140252F57:
            # `lea r13, [rip -> image base] / jmp` into a loop whose body indexes [r13 + ...]); nothing reuses the
            # register for a different global in between without the tracker seeing the write.
            for r in [r for r, at in set_at.items() if block is not None and at >= block and base.get(r) != img.base]:
                base.pop(r, None)
        if block is None or prev_jump is not None or (prev_end is not None and ins.address != prev_end):
            block = ins.address                          # a jump (taken or not) ends a block
        prev_jump = ins.mnemonic if ins.mnemonic.startswith("j") else None
        prev_end = ins.address + ins.size
        if ins.mnemonic in ("ret", "int3"):
            base = {}
        elif ins.mnemonic == "call":                     # a call keeps only the nonvolatile registers
            from capstone.x86 import (X86_REG_RAX, X86_REG_RCX, X86_REG_RDX, X86_REG_R8, X86_REG_R9,
                                      X86_REG_R10, X86_REG_R11)
            for r in (X86_REG_RAX, X86_REG_RCX, X86_REG_RDX, X86_REG_R8, X86_REG_R9, X86_REG_R10, X86_REG_R11):
                base.pop(r, None)
        ops = ins.operands
        yield ins, base
        # then what this instruction leaves in its destination register
        dst = ops[0].reg if ops and ops[0].type == X86_OP_REG else None
        if dst is not None and full_reg(ins, dst) != dst:
            base.pop(full_reg(ins, dst), None)           # a 32/16/8-bit write: the 64-bit base is gone
            dst = None
        if dst is not None:
            full = dst
            if ins.mnemonic == "lea" and ops[1].mem.base == X86_REG_RIP:
                base[full] = ins.address + ins.size + ops[1].mem.disp
                set_at[full] = ins.address
            elif (ins.mnemonic == "lea" and ops[1].mem.disp == 0 and
                  (ops[1].mem.base in base) != (ops[1].mem.index in base)):
                # base + an element offset in the other register: still that base
                base[full] = base[ops[1].mem.base] if ops[1].mem.base in base else base[ops[1].mem.index]
                set_at[full] = ins.address
            elif (ins.mnemonic == "add" and full in base and len(ops) == 2 and ops[1].type == X86_OP_REG
                  and ops[1].reg not in base):
                pass                                    # tracked base + an offset register: keeps the base
            elif ins.mnemonic == "mov" and len(ops) == 2 and ops[1].type == X86_OP_REG and ops[1].reg in base:
                base[full] = base[ops[1].reg]
                set_at[full] = ins.address
            else:
                base.pop(full, None)
        # anything else the instruction writes forgets its base
        try:
            _, written = ins.regs_access()
            for w in written:
                if w != dst:
                    base.pop(full_reg(ins, w), None)
        except Exception:
            pass


def collect_folded(img, insns, regions):
    """register-relative operands whose base register holds the address of ANOTHER global: `lea rsi, [rip + A]`
    then `[rsi + disp]` with A + disp inside a region (the compiler folds neighbouring globals onto one base).
    The base is followed through copies (mov rD, rS / lea rD, [rS + rI]) within a function; any other write to a
    register forgets it. (va, len, disp_at, region, stock disp, base address)"""
    bounds = [(lo, lo + size, i) for i, (name, lo, size, new, expect, why) in enumerate(regions)]
    out = []
    for ins, base in track_bases(img, insns):
        ops = ins.operands
        # uses first (the instruction reads its base before writing its destination)
        for op in ops:
            if op.type != X86_OP_MEM or op.mem.base == X86_REG_RIP:
                continue
            tracked = [r for r in (op.mem.base, op.mem.index) if r in base]
            if len(tracked) == 1 and (op.mem.index == X86_REG_INVALID or op.mem.scale == 1 or tracked[0] == op.mem.base):
                b0 = base[tracked[0]]
                target = b0 + op.mem.disp
                if region_of(regions, b0) is not None:
                    continue                            # collect_inner's
                for lo, hi, r in bounds:
                    if lo <= target < hi and not (lo <= b0 < hi + 0x100000) and b0 != img.base:
                        if disp32_at(ins, op.mem.disp):
                            out.append((ins.address, ins.size, ins.disp_offset, r, op.mem.disp, b0))
    return out


def collect_start_ends(img, insns, regions, bad):
    """refuse a lea of a region's first bytes that a loop compares a pointer against, unless reviewed"""
    from capstone.x86 import X86_OP_REG
    starts = {lo: name for name, lo, size, new, expect, why in regions}
    for k, ins in enumerate(insns):
        if ins.mnemonic != "lea" or ins.operands[1].mem.base != X86_REG_RIP:
            continue
        t = ins.address + ins.size + ins.operands[1].mem.disp
        hit = [lo for lo in starts if lo <= t < lo + 0x40]
        if not hit or ins.address in START_REVIEWED or ins.address in OWNED or ins.address in SENTINEL_VAS:
            continue
        dst = ins.operands[0].reg
        for x in insns[k + 1:k + 24]:
            if (x.mnemonic == "cmp" and len(x.operands) == 2 and all(o.type == X86_OP_REG for o in x.operands)
                    and dst in (x.operands[0].reg, x.operands[1].reg)):
                bad.append("%#x (%s %s): %s + %#x compared with a pointer at %#x - the end of the array before "
                           "it? review it (OWNED to leave it, START_REVIEWED if it is the region)"
                           % (ins.address, ins.mnemonic, ins.op_str, starts[hit[0]], t - hit[0], x.address))
                break


def collect_sentinels(img, regions):
    names = [r[0] for r in regions]
    out = []
    for va, region, past, why in SENTINELS:
        i = names.index(region)
        name, lo, size, new, expect, w = regions[i]
        ins = one(img, va)
        mem = [op.mem for op in ins.operands if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP]
        if not mem or ins.disp_size != 4:
            raise ValueError("sentinel %#x: no rip-relative operand" % va)
        target = va + ins.size + mem[0].disp
        if target != lo + size + past:
            raise ValueError("sentinel %#x: points at %#x, the row says %s end + %#x = %#x"
                             % (va, target, name, past, lo + size + past))
        out.append((va, ins.size, ins.disp_offset, 1, i, mem[0].disp))
    return out


def collect_clamps(img):
    out = []
    for va, count, why in CLAMPS:
        ins = one(img, va)
        mem = [op.mem for op in ins.operands if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP]
        if not mem or ins.disp_size != 4 or va + ins.size + mem[0].disp != count:
            raise ValueError("clamp %#x (%s %s): does not read %#x" % (va, ins.mnemonic, ins.op_str, count))
        out.append((va, ins.size, ins.disp_offset, mem[0].disp, why))
    return out


def encode_patch(img, row):
    name, va, kind, stock, ours, dual, why = row
    ins = one(img, va)
    raw = bytearray(ins.bytes)
    if kind == "raw":
        old = bytes.fromhex(stock)
        got = img.read(va, len(old))
        if got != old:
            raise ValueError("%s @%#x: stock bytes %s, the image has %s" % (name, va, old.hex(), got.hex() if got else None))
        if ours.startswith("jmp:"):
            new = b"\xE9" + struct.pack("<i", int(ours[4:], 16) - (va + 5))
        else:
            new = bytes.fromhex(ours)
        if len(old) > 32:
            raise ValueError("%s @%#x: a row holds at most 32 bytes" % (name, va))
        if len(new) != len(old):
            raise ValueError("%s @%#x: ours is %d bytes, stock %d" % (name, va, len(new), len(old)))
        return old, new, ins
    if kind == "imm":
        at, size = ins.imm_offset, ins.imm_size
    elif kind == "disp":
        at, size = ins.disp_offset, ins.disp_size
    else:
        raise ValueError("%s: kind %r" % (name, kind))
    if not size:
        raise ValueError("%s @%#x (%s %s): no %s field" % (name, va, ins.mnemonic, ins.op_str, kind))
    fmt = {1: "<b", 2: "<h", 4: "<i"}[size]
    have = struct.unpack_from(fmt, raw, at)[0]
    if have != stock and have & ((1 << 8 * size) - 1) != stock & ((1 << 8 * size) - 1):
        raise ValueError("%s @%#x (%s %s): %s is %#x, the row says %#x" % (name, va, ins.mnemonic, ins.op_str, kind, have, stock))
    lim = 1 << (8 * size - 1)
    if not -lim <= ours < lim:
        raise ValueError("%s @%#x: %#x does not fit the %d-byte %s field" % (name, va, ours, size, kind))
    new = bytearray(raw)
    struct.pack_into(fmt, new, at, ours)
    return bytes(raw), bytes(new), ins


def build(img):
    bad = []
    insns = disassemble(img)
    ops = collect_operands(img, insns, REGIONS, bad)
    try:
        ends = collect_sentinels(img, REGIONS)
    except ValueError as e:
        bad.append(str(e))
        ends = []
    for i, (name, lo, size, new, expect, why) in enumerate(REGIONS):
        n = sum(1 for o in ops if o[4] == i)
        if expect is not None and n != expect:
            bad.append("region %s: %d operands in the image, the table expects %d" % (name, n, expect))
    # an absolute pointer into a region (a .data table, a vtable) would keep pointing at the stock array
    rel = img.relocs()
    for at in rel:
        v = img.read(at, 8)
        if not v:
            continue
        p = struct.unpack("<Q", v)[0]
        for name, lo, size, new, expect, why in REGIONS:
            if lo <= p < lo + size:
                bad.append("region %s: absolute pointer %#x at %#x (relocation table)" % (name, p, at))
    try:
        clamps = collect_clamps(img)
    except ValueError as e:
        bad.append(str(e))
        clamps = []
    patches = []
    for row in PATCHES:
        try:
            old, new, ins = encode_patch(img, row)
        except ValueError as e:
            bad.append(str(e))
            continue
        patches.append((row, old, new))
    hooks = []
    for name, va, stock, why in HOOKS:
        ins = one(img, va)
        if stock.startswith("call:"):
            stock = ("e8" + struct.pack("<i", int(stock[5:], 16) - (va + 5)).hex())
        want = bytes.fromhex(stock) if stock else bytes(ins.bytes[:0])
        got = img.read(va, max(len(want), 5))
        if stock and not got.startswith(want):
            bad.append("hook %s @%#x: stock bytes %s, the image has %s" % (name, va, want.hex(), got.hex()))
        hooks.append((name, va, got[:max(len(want), 5)], why))
    # rows must not overlap one another or a relocated operand
    spans = [(r[0][1], r[0][1] + len(r[1]), "patch " + r[0][0]) for r in patches]
    spans += [(va, va + len(b), "hook " + n) for n, va, b, w in hooks]
    spans += [(o[0] + o[2], o[0] + o[2] + 4, "operand %#x" % o[0]) for o in ops + ends]
    spans += [(f[0] + f[2], f[0] + f[2] + 4, "folded %#x" % f[0]) for f in collect_folded(img, insns, REGIONS)]
    spans += [(c[0] + c[2], c[0] + c[2] + 4, "clamp %#x" % c[0]) for c in clamps]
    folded = collect_folded(img, insns, REGIONS)
    if len(folded) != FOLDED_EXPECT:
        bad.append("folded operands: %d in the image, the table expects %d" % (len(folded), FOLDED_EXPECT))
    inner = collect_inner(img, insns, REGIONS, bad)
    collect_start_ends(img, insns, REGIONS, bad)
    spans += [(f[0] + f[2], f[0] + f[2] + 4, "inner %#x" % f[0]) for f in inner]
    spans.sort()
    for a, b in zip(spans, spans[1:]):
        if b[0] < a[1]:
            bad.append("%s overlaps %s" % (a[2], b[2]))
    untracked = sum(1 for f in inner if f[6])
    if untracked != CG_REL_EXPECT:
        bad.append("untracked cg_s-relative operands: %d in the image, the table expects %d" % (untracked, CG_REL_EXPECT))
    if len(inner) - untracked != INNER_EXPECT:
        bad.append("tracked inner operands: %d in the image, the table expects %d" % (len(inner) - untracked, INNER_EXPECT))
    for va in sorted(set(NOSHIFT) - {o[0] for o in ops}):
        bad.append("%#x (NOSHIFT: %s): no operand into a region there" % (va, NOSHIFT[va]))
    ops = ([o + (2 if o[0] in NOSHIFT else 0, 0) for o in ops] + [o + (1, 0) for o in ends] +
           [(va, ln, at, 2, r, disp, 0, b) for va, ln, at, r, disp, b in folded] +
           [(va, ln, at, 3, r, disp, 0, b) for va, ln, at, r, disp, b, u in inner])
    return ops, (patches, clamps), hooks, bad


def cbytes(b):
    return "{" + ", ".join("0x%02X" % x for x in b) + "}"


def render(img, ops, pc, hooks):
    patches, clamps = pc
    L = []
    w = L.append
    w("#pragma once")
    w("")
    w("// IW4x-32: the x64 engine tables (server and client), GENERATED by iw4x32/tools/gen_x64_engine.py - do not edit.")
    w("// Re-run the generator after changing it; gen_x64_engine.py --check says whether this file is current.")
    w("//")
    w("// Image: iw4x_x64.exe sha256 %s, image base 0x%X." % (IMAGE_SHA256, IMAGE_BASE))
    w("// Layout: players 0..%d, spare %d..%d, body clones %d..%d (stock: players 0..17, clones 18..25)."
      % (PLAYERS - 1, PLAYERS, CLONE_BASE - 1, CLONE_BASE, NUM_ENT - 1))
    w("")
    w("#include <cstdint>")
    w("")
    w("namespace IW4x32X64")
    w("{")
    w("  inline constexpr std::uint64_t IMAGE_BASE = 0x%XULL;" % IMAGE_BASE)
    w("  inline constexpr int PLAYERS = %d;" % PLAYERS)
    w("  inline constexpr int STOCK_PLAYERS = %d;" % STOCK)
    w("  inline constexpr int CLONE_BASE = %d;" % CLONE_BASE)
    w("  inline constexpr int NUM_ENTITIES = %d;" % NUM_ENT)
    w("")
    w("  // split = the stock offset where the grown bytes go (stockSize: at the end); what follows moves up by them")
    w("  struct Region { const char* name; std::uint64_t lo; std::uint32_t stockSize; std::uint32_t size; std::uint32_t split; };")
    w("  struct Operand { std::uint64_t va; std::uint8_t len; std::uint8_t dispAt; std::uint8_t rip; std::uint8_t region; std::int32_t disp; std::uint8_t end; std::uint64_t foldBase; };")
    w("  struct Patch { const char* name; std::uint64_t va; std::uint8_t len; bool dual; std::uint8_t stock[32]; std::uint8_t ours[32]; };")
    w("  struct Clamp { std::uint64_t va; std::uint8_t len; std::uint8_t dispAt; std::int32_t disp; };")
    w("  struct HookSite { const char* name; std::uint64_t va; std::uint8_t len; std::uint8_t stock[32]; };")
    w("")
    w("  enum RegionId")
    w("  {")
    for i, r in enumerate(REGIONS):
        w("    REGION_%s = %d, // %s" % (r[0].upper(), i, r[5]))
    w("    REGION_COUNT = %d," % len(REGIONS))
    w("  };")
    w("")
    w("  inline constexpr Region REGIONS[] =")
    w("  {")
    for name, lo, size, new, expect, why in REGIONS:
        w('    {"%s", 0x%XULL, 0x%X, 0x%X, 0x%X},' % (name, lo, size, new, SPLITS.get(name, size)))
    w("  };")
    w("")
    w("  // every operand into a region, collected from the image (stock displacement, checked before it is rewritten);")
    w("  // end 1 = a loop's end pointer past the region (SENTINELS), which moves with the region's end;")
    w("  // end 2 = inside a split region past its split but meaning row 18 of the grown array (NOSHIFT): no shift;")
    w("  // rip 2 = folded: [reg + disp] with reg = foldBase (another global's address), disp rewritten to reach the move;")
    w("  // rip 3 = inner: [reg + disp] with reg = foldBase INSIDE a moved region (it moves too): disp = map(foldBase + disp) - map(foldBase)")
    w("  // (region = the target's region)")
    w("  inline constexpr Operand OPERANDS[] =")
    w("  {")
    for va, ln, at, rip, reg, disp, end, fb in ops:
        w("    {0x%XULL, %d, %d, %d, %d, %d, %d, 0x%XULL}," % (va, ln, at, rip, reg, disp, end, fb))
    w("  };")
    w("")
    w("  inline constexpr Patch PATCHES[] =")
    w("  {")
    for row, old, new in patches:
        name, va, kind, stock, ours, dual, why = row
        w("    // %s" % why)
        w('    {"%s", 0x%XULL, %d, %s, %s, %s},' % (name, va, len(old), "true" if dual else "false", cbytes(old), cbytes(new)))
    w("  };")
    w("")
    w("  // reads of a slot count by code that keeps 18 rows of its own: pointed at min(count, 18)")
    w("  inline constexpr Clamp CLAMPS[] =")
    w("  {")
    for va, ln, at, disp, why in clamps:
        w("    {0x%XULL, %d, %d, %d}, // %s" % (va, ln, at, disp, why))
    w("  };")
    w("")
    w("  enum HookId")
    w("  {")
    for i, (name, va, b, why) in enumerate(hooks):
        w("    HOOK_%s = %d, // %s" % (name.upper(), i, why))
    w("    HOOK_COUNT = %d," % len(hooks))
    w("  };")
    w("")
    w("  inline constexpr HookSite HOOKS[] =")
    w("  {")
    for name, va, b, why in hooks:
        w('    {"%s", 0x%XULL, %d, %s},' % (name, va, len(b), cbytes(b)))
    w("  };")
    w("}")
    w("")
    return "\n".join(L)


def generate(img):
    ops, patches, hooks, bad = build(img)
    if bad:
        sys.exit("gen_x64_engine: refused:\n  " + "\n  ".join(bad))
    return render(img, ops, patches, hooks), ops, patches, hooks


def self_test(img):
    """plant one bad row of every kind; each must be refused"""
    global REGIONS, PATCHES, HOOKS
    saved = (list(REGIONS), list(PATCHES), list(HOOKS))
    cases = []

    def case(label, mutate):
        REGIONS[:], PATCHES[:], HOOKS[:] = list(saved[0]), list(saved[1]), list(saved[2])
        SENTINELS[:] = saved_s
        CLAMPS[:] = saved_c
        RVA_REVIEWED.clear(); RVA_REVIEWED.update(saved_r)
        INNER_REVIEWED.clear(); INNER_REVIEWED.update(saved_i)
        OWNED.clear(); OWNED.update(saved_o)
        globals()["SPLITS"] = dict(saved_sp)
        mutate()
        ops, patches, hooks, bad = build(img)
        cases.append((label, bool(bad), bad[:1]))

    def wrong_count():
        r = REGIONS[0]
        REGIONS[0] = r[:4] + (r[4] + 1,) + r[5:]

    def wrong_stock_imm():
        p = PATCHES[0]
        PATCHES[0] = p[:3] + (p[3] + 1,) + p[4:]

    def wrong_raw():
        p = [x for x in PATCHES if x[2] == "raw"][0]
        i = PATCHES.index(p)
        PATCHES[i] = p[:3] + ("90" * (len(p[3]) // 2),) + p[4:]

    def too_wide():
        p = [x for x in PATCHES if x[2] == "disp"][0]     # a disp8 row: 0x1000 has no byte form
        i = PATCHES.index(p)
        PATCHES[i] = p[:4] + (0x1000,) + p[5:]

    def wrong_hook():
        h = HOOKS[1]
        HOOKS[1] = (h[0], h[1], "cccccccccc", h[3])

    def overlap():
        p = PATCHES[0]
        PATCHES.append(("planted_overlap", p[1], p[2], p[3], p[4], p[5], "overlap"))

    def wrong_region():
        i = [r[0] for r in REGIONS].index("svs_clients")   # svs.clients one element late: its base operands miss
        r = REGIONS[i]
        REGIONS[i] = (r[0], r[1] + CLIENT_S) + r[2:]

    def wrong_split():
        global SPLITS
        SPLITS = {"cg": CG_TAIL + CLIENTINFO}               # the grown rows one row late: tail operands miss

    def unreviewed_inner():
        INNER_REVIEWED.pop(0x1400E6FD0)

    def unreviewed_start_end():
        OWNED.pop(0x1400D9CCA)

    def missing_owned():
        OWNED[0x1400D6E20] = "planted: no operand there"

    def wrong_sentinel():
        va, region, past, why = SENTINELS[0]
        SENTINELS[0] = (va, region, past + 8, why)

    def wrong_clamp():
        va, count, why = CLAMPS[0]
        CLAMPS[0] = (va, count + 4, why)

    def unreviewed_rva():
        RVA_REVIEWED.pop(0x14023DD22)

    saved_s = list(SENTINELS)
    saved_c = list(CLAMPS)
    saved_r = dict(RVA_REVIEWED)
    saved_i = dict(INNER_REVIEWED)
    saved_o = dict(OWNED)
    saved_sp = dict(SPLITS)
    for label, fn in (("clamp target", wrong_clamp), ("sentinel distance", wrong_sentinel), ("operand count", wrong_count), ("imm stock value", wrong_stock_imm),
                      ("raw stock bytes", wrong_raw), ("value too wide", too_wide), ("hook bytes", wrong_hook),
                      ("overlapping rows", overlap), ("moved region", wrong_region), ("unreviewed RVA", unreviewed_rva),
                      ("cg split offset", wrong_split), ("unreviewed inner", unreviewed_inner),
                      ("missing OWNED", missing_owned), ("start-of-region end", unreviewed_start_end)):
        case(label, fn)
    REGIONS[:], PATCHES[:], HOOKS[:] = saved
    SENTINELS[:] = saved_s
    CLAMPS[:] = saved_c
    RVA_REVIEWED.clear(); RVA_REVIEWED.update(saved_r)
    INNER_REVIEWED.clear(); INNER_REVIEWED.update(saved_i)
    OWNED.clear(); OWNED.update(saved_o)
    globals()["SPLITS"] = dict(saved_sp)
    ok = True
    for label, refused, why in cases:
        print("%-18s %s %s" % (label, "refused" if refused else "NOT REFUSED", why[0] if why else ""))
        ok &= refused
    ops, patches, hooks, bad = build(img)
    print("clean tables       %s" % ("ok" if not bad else "REFUSED: " + bad[0]))
    ok &= not bad
    print("self-test: %s" % ("ok" if ok else "FAIL"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--exe")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--out", default=OUT)
    a = ap.parse_args()
    img = find_image(a.exe)
    if a.self_test:
        return self_test(img)
    text, ops, patches, hooks = generate(img)
    if a.check:
        have = open(a.out, encoding="utf-8").read() if os.path.exists(a.out) else ""
        if have != text:
            print("gen_x64_engine --check: %s is not what the image gives - re-run the generator" % os.path.relpath(a.out, ROOT))
            return 1
        print("gen_x64_engine --check: ok (%d operands, %d patches, %d clamps, %d hooks)" % (len(ops), len(patches[0]), len(patches[1]), len(hooks)))
        return 0
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("wrote %s: %d operands, %d patches, %d clamps, %d hooks" % (os.path.relpath(a.out, ROOT), len(ops), len(patches[0]), len(patches[1]), len(hooks)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
