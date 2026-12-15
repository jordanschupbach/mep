#ifndef MEP_LUA_BIND_TEST_H
#define MEP_LUA_BIND_TEST_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_ctest_parse_list(struct lua_State *lua);
int l_ctest_parse_line(struct lua_State *lua);
int l_ctest_parse_output(struct lua_State *lua);
int l_ctest_name_regex(struct lua_State *lua);
int l_test_protocol_parse_line(struct lua_State *lua);
int l_test_protocol_cases(struct lua_State *lua);
int l_test_protocol_parse_output(struct lua_State *lua);
int l_test_driver_path(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
