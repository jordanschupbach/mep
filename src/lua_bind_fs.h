#ifndef MEP_LUA_BIND_FS_H
#define MEP_LUA_BIND_FS_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_list_dir(struct lua_State *lua);
int l_is_image_path(struct lua_State *lua);
int l_fs_mkdir(struct lua_State *lua);
int l_fs_mkdirp(struct lua_State *lua);
int l_fs_exists(struct lua_State *lua);
int l_fs_mtime(struct lua_State *lua);
int l_fs_chmod(struct lua_State *lua);
int l_fs_create_file(struct lua_State *lua);
int l_fs_rename(struct lua_State *lua);
int l_fs_delete(struct lua_State *lua);
int l_fs_copy(struct lua_State *lua);
int l_fs_image_stamps(struct lua_State *lua);
int l_getcwd(struct lua_State *lua);
int l_chdir(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
