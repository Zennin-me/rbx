#pragma once
#include "lua.hpp"
#include "closures.hpp"

#define LRET(tv) do { PushTV(tv); return 1; } while(0)

// Core environment / closure API.
std::string GetExecutorHwid();
std::string GetExecutorUserId();
int __fastcall fn_identifyexecutor(void*);
int __fastcall fn_getgenv(void*);
int __fastcall fn_getrenv(void*);
int __fastcall fn_getfenv(void*);
int __fastcall fn_setfenv(void*);
int __fastcall fn_checkcaller(void*);
int __fastcall fn_nil(void*);
int __fastcall fn_noop(void*);
int __fastcall fn_iscclosure(void*);
int __fastcall fn_islclosure(void*);
int __fastcall fn_isexecutorclosure(void*);
int __fastcall fn_newcclosure(void*);
int __fastcall fn_clonefunction(void*);
int __fastcall fn_hookfunction(void*);
bool HookClosureInternal(uint64_t f, uint64_t gcl, uint64_t& backupOut);
int __fastcall fn_restorefunction(void*);
int __fastcall fn_isfunctionhooked(void*);
int __fastcall fn_ns_debug_override(void*);
int __fastcall fn_ns_set_helper(void*);
int __fastcall fn_ns_game_index(void*);
int __fastcall fn_loadstring(void*);
int __fastcall fn_ns_scan_gc(void*);
int __fastcall fn_ns_scan_instances(void*);
int __fastcall fn_getcallingscript(void*);
std::vector<uint64_t> GcCollectBlocksOfType(uint64_t L, uint8_t type);
int __fastcall fn_getreg(void*);
int __fastcall fn_getfunctionhash(void*);
int __fastcall fn_ns_clear_namecall(void*);
int __fastcall fn_ns_get_cclosure_name(void*);
int __fastcall fn_ns_gc_collect(void*);

// Filesystem API.
int __fastcall fn_readfile(void*);
int __fastcall fn_writefile(void*);
int __fastcall fn_appendfile(void*);
int __fastcall fn_isfile(void*);
int __fastcall fn_isfolder(void*);
int __fastcall fn_makefolder(void*);
int __fastcall fn_delfile(void*);
int __fastcall fn_delfolder(void*);
int __fastcall fn_listfiles(void*);
int __fastcall fn_loadfile(void*);
int __fastcall fn_dofile(void*);

// Crypto / compression API.
int __fastcall fn_b64enc(void*);
int __fastcall fn_b64dec(void*);
int __fastcall fn_crypt_hash(void*);
int __fastcall fn_crypt_random(void*);
int __fastcall fn_crypt_hmac(void*);
int __fastcall fn_crypt_generatekey(void*);
int __fastcall fn_crypt_generatebytes(void*);
int __fastcall fn_crypt_encrypt(void*);
int __fastcall fn_crypt_decrypt(void*);
int __fastcall fn_lz4compress(void*);
int __fastcall fn_lz4decompress(void*);

// System / instance / utility API.
int __fastcall fn_setclipboard(void*);
int __fastcall fn_isrbxactive(void*);
int __fastcall fn_getthreadidentity(void*);
int __fastcall fn_setthreadidentity(void*);
int __fastcall fn_setfpscap(void*);
int __fastcall fn_getrawmetatable(void*);
int __fastcall fn_setrawmetatable(void*);
int __fastcall fn_isreadonly(void*);
int __fastcall fn_setreadonly(void*);
int __fastcall fn_getnamecallmethod(void*);
int __fastcall fn_fireclickdetector(void*);
int __fastcall fn_messagebox(void*);
int __fastcall fn_rconsoleprint(void*);
int __fastcall fn_rconsolesettitle(void*);
int __fastcall fn_rconsoleinput(void*);
int __fastcall fn_rconsolecreate(void*);
int __fastcall fn_rconsoleshow(void*);
int __fastcall fn_rconsolehide(void*);
int __fastcall fn_rconsoledestroy(void*);
int __fastcall fn_rconsoleclear(void*);
int __fastcall fn_mousemoveabs(void*);
int __fastcall fn_mousemoverel(void*);
int __fastcall fn_mousescroll(void*);
int __fastcall fn_mouse1click(void*);
int __fastcall fn_mouse1press(void*);
int __fastcall fn_mouse1release(void*);
int __fastcall fn_mouse2click(void*);
int __fastcall fn_mouse2press(void*);
int __fastcall fn_mouse2release(void*);
int __fastcall fn_keypress(void*);
int __fastcall fn_keyrelease(void*);
int __fastcall fn_keyclick(void*);
int __fastcall fn_openfiledialog(void*);
int __fastcall fn_openfilesdialog(void*);
int __fastcall fn_openfolderdialog(void*);
int __fastcall fn_savefiledialog(void*);
int __fastcall fn_queue_on_teleport(void*);
int __fastcall fn_getcustomasset(void*);
int __fastcall fn_gethui(void*);
int __fastcall fn_cloneref(void*);
int __fastcall fn_compareinstances(void*);

// Script inspection API.
int __fastcall fn_getscriptbytecode(void*);
int __fastcall fn_getscriptclosure(void*);
int __fastcall fn_getscriptfromthread(void*);
int __fastcall fn_getscripthash(void*);
int __fastcall fn_getsenv(void*);
int __fastcall fn_ns_script_is_running(void*);
int __fastcall fn_decompile(void*);

// HTTP API.
int __fastcall fn_request(void*);
int __fastcall fn_ns_ws_open(void*);
int __fastcall fn_ns_ws_send(void*);
int __fastcall fn_ns_ws_poll(void*);
int __fastcall fn_ns_ws_close(void*);
int __fastcall fn_ns_http_get(void*);
int __fastcall fn_ns_http_post(void*);
int __fastcall fn_ns_http_async(void*);
int __fastcall fn_ns_http_poll(void*);

// Debug library.
int __fastcall fn_getfpscap(void*);
int __fastcall fn_clearteleportqueue(void*);
int __fastcall fn_ns_elevate_thread(void*);
int __fastcall fn_ns_find_coregui(void*);
int __fastcall fn_ns_get_service(void*);
int __fastcall fn_ns_service_caps_push(void*);
int __fastcall fn_ns_service_caps_pop(void*);
int __fastcall fn_ns_is_avatar_editor(void*);
int __fastcall fn_gethwid(void*);
int __fastcall fn_ns_clean_getgenv(void*);
int __fastcall fn_ns_set_clean_env(void*);
int __fastcall fn_ns_set_game_namecall_hook(void*);
int __fastcall fn_ns_set_game_index_hook(void*);
int __fastcall fn_ns_set_namecall_method(void*);
int __fastcall fn_ns_arm_index_bypass(void*);
int __fastcall fn_ns_instance_namecall_original(void*);
int __fastcall fn_ns_instance_index_original(void*);
void ResetInstanceHooks();
bool InstallInstanceHooks();
int __fastcall fn_debug_getconstant(void*);
int __fastcall fn_debug_getconstants(void*);
int __fastcall fn_debug_getinfo(void*);
int __fastcall fn_debug_info(void*);
int __fastcall fn_ns_set_special_name(void*);
int __fastcall fn_debug_getproto(void*);
int __fastcall fn_debug_getprotos(void*);
int __fastcall fn_debug_getstack(void*);
int __fastcall fn_debug_getupvalue(void*);
int __fastcall fn_debug_getupvalues(void*);
int __fastcall fn_debug_setconstant(void*);
int __fastcall fn_debug_setstack(void*);
int __fastcall fn_debug_setupvalue(void*);
int __fastcall fn_ns_set_proto_mt(void*);
int __fastcall fn_ns_proto_index(void*);
int __fastcall fn_ns_proto_info(void*);

// Instance / reflection API.
int __fastcall fn_getcallbackvalue(void*);
int __fastcall fn_gethiddenproperty(void*);
int __fastcall fn_sethiddenproperty(void*);
int __fastcall fn_isscriptable(void*);
int __fastcall fn_setscriptable(void*);
uint64_t ScriptableOverrideApply(uint64_t inst, const std::string& prop, uint32_t& oldFlags);
void ScriptableOverrideRestore(uint64_t descriptor, uint32_t oldFlags);
int __fastcall fn_firetouchinterest(void*);
int __fastcall fn_fireproximityprompt(void*);
int __fastcall fn_cache_invalidate(void*);
int __fastcall fn_cache_iscached(void*);
int __fastcall fn_cache_replace(void*);
int __fastcall fn_hookmetamethod(void*);
int __fastcall fn_ns_conn_scan(void*);
int __fastcall fn_ns_conn_action(void*);
int __fastcall fn_ns_signal_args(void*);
int __fastcall fn_ns_replicate_signal(void*);
int __fastcall fn_ns_signal_info(void*);
void ResetSignalsApiState();
void ResetDrawingOverlay();
int __fastcall fn_ns_draw_create(void*);
int __fastcall fn_ns_draw_destroy(void*);
int __fastcall fn_ns_draw_clear(void*);
int __fastcall fn_ns_draw_set_number(void*);
int __fastcall fn_ns_draw_set_bool(void*);
int __fastcall fn_ns_draw_set_color(void*);
int __fastcall fn_ns_draw_set_vec(void*);
int __fastcall fn_ns_draw_set_string(void*);
int __fastcall fn_ns_draw_measure(void*);
int __fastcall fn_ns_draw_set_capture_excluded(void*);
int __fastcall fn_ns_draw_is_capture_excluded(void*);

// FastFlags API.
int __fastcall fn_getfflag(void*);
int __fastcall fn_setfflag(void*);
int __fastcall fn_getfflagtype(void*);

// RakNet API.
int __fastcall fn_ns_raknet_init(void*);
int __fastcall fn_raknet_send(void*);
int __fastcall fn_raknet_receive(void*);
int __fastcall fn_raknet_add_send_hook(void*);
int __fastcall fn_raknet_add_receive_hook(void*);
int __fastcall fn_raknet_remove_send_hook(void*);
int __fastcall fn_raknet_remove_receive_hook(void*);
int __fastcall fn_raknet_clear_send_hooks(void*);
int __fastcall fn_raknet_clear_receive_hooks(void*);
int __fastcall fn_raknet_get_send_hooks(void*);
int __fastcall fn_raknet_get_receive_hooks(void*);
int __fastcall fn_raknet_is_enabled(void*);
int __fastcall fn_raknet_hook_all(void*);
int __fastcall fn_raknet_get_stats(void*);
