/*
* lmarshal.c
* A Lua library for serializing and deserializing Lua values
* Richard Hundt <richardhundt@gmail.com>
*
* License: MIT
*
* Copyright (c) 2010 Richard Hundt
*
* Permission is hereby granted, free of charge, to any person
* obtaining a copy of this software and associated documentation
* files (the "Software"), to deal in the Software without
* restriction, including without limitation the rights to use,
* copy, modify, merge, publish, distribute, sublicense, and/or sell
* copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following
* conditions:
*
* The above copyright notice and this permission notice shall be
* included in all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
* OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
* NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
* HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
* WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
* OTHER DEALINGS IN THE SOFTWARE.
*/

#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>

#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"
#include "lmarshal.h"


#define MAR_TREF 1
#define MAR_TVAL 2
#define MAR_TUSR 3

#define MAR_CHR 1
#define MAR_I32 4
#define MAR_I64 8

#define MAR_MAGIC 0x8e
#define SEEN_IDX  3

static int mar_read_uleb128(const unsigned char *p, size_t len, size_t *pos, uint32_t *out)
{
    uint32_t v = 0;
    unsigned int shift = 0;
    while (*pos < len && shift < 35) {
        unsigned char b = p[(*pos)++];
        v |= (uint32_t)(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            *out = v;
            return 1;
        }
        shift += 7;
    }
    return 0;
}

static int mar_is_legacy_ctime_bc(const char *bc, size_t len)
{
    const unsigned char *p = (const unsigned char *)bc;
    size_t pos = 0;
    size_t proto_end;
    uint32_t flags, proto_len, sizekgc, sizekn, numbc, sizedbg, dummy, i;
    unsigned char ver, pflags, numparams, sizeuv;
    unsigned int found_mask = 0;

    if (!bc || len < 16 || len > 1024)
        return 0;
    if (p[0] != 0x1B || p[1] != 'L' || p[2] != 'J')
        return 0;
    ver = p[3];
    if (ver != 1 && ver != 2)
        return 0;
    pos = 4;

    if (!mar_read_uleb128(p, len, &pos, &flags))
        return 0;
    /* Must be legacy non-GC64 (BCDUMP_F_FR2 == 0x08 clear). */
    if ((flags & 0x08u) != 0)
        return 0;
    /* Skip chunkname if not stripped (BCDUMP_F_STRIP == 0x02). */
    if ((flags & 0x02u) == 0) {
        uint32_t namelen;
        if (!mar_read_uleb128(p, len, &pos, &namelen) || namelen > len - pos)
            return 0;
        pos += namelen;
    }

    /* Expect a single prototype followed immediately by the 0U terminator. */
    if (!mar_read_uleb128(p, len, &pos, &proto_len) || proto_len == 0)
        return 0;
    if (proto_len >= len - pos)
        return 0;
    proto_end = pos + proto_len;
    if (p[proto_end] != 0)
        return 0;

    /* Proto header: flagsB numparamsB framesizeB numuvB numkgcU numknU numbcU. */
    if (proto_end - pos < 4)
        return 0;
    pflags = p[pos++];
    numparams = p[pos++];
    pos++; /* framesize */
    sizeuv = p[pos++];

    /* game_CTime___persist restorer: no child protos, not vararg, 0 params, 7 upvals. */
    if ((pflags & 0x03u) != 0 || numparams != 0 || sizeuv != 7)
        return 0;

    if (!mar_read_uleb128(p, proto_end, &pos, &sizekgc) ||
        !mar_read_uleb128(p, proto_end, &pos, &sizekn) ||
        !mar_read_uleb128(p, proto_end, &pos, &numbc))
        return 0;

    /* Expect exactly 3 GC string constants ("game", "CTime", "set"), 0 numeric constants, small body. */
    if (sizekgc != 3 || sizekn != 0 || numbc == 0 || numbc > 32)
        return 0;

    if ((flags & 0x02u) == 0) {
        if (!mar_read_uleb128(p, proto_end, &pos, &sizedbg))
            return 0;
        if (sizedbg != 0) {
            if (!mar_read_uleb128(p, proto_end, &pos, &dummy) ||
                !mar_read_uleb128(p, proto_end, &pos, &dummy))
                return 0;
        }
    }

    /* Skip bytecode instructions (numbc * 4) and upvalue refs (sizeuv * 2). */
    if ((size_t)numbc * 4u + (size_t)sizeuv * 2u > proto_end - pos)
        return 0;
    pos += (size_t)numbc * 4u + (size_t)sizeuv * 2u;

    /* Verify the 3 GC constants are exclusively "game", "CTime", and "set". */
    for (i = 0; i < sizekgc; ++i) {
        uint32_t tp, slen;
        const char *s;
        if (!mar_read_uleb128(p, proto_end, &pos, &tp) || tp < 5u)
            return 0;
        slen = tp - 5u;
        if (slen > proto_end - pos)
            return 0;
        s = (const char *)(p + pos);
        pos += slen;
        if (slen == 4 && memcmp(s, "game", 4) == 0)
            found_mask |= 1u;
        else if (slen == 5 && memcmp(s, "CTime", 5) == 0)
            found_mask |= 2u;
        else if (slen == 3 && memcmp(s, "set", 3) == 0)
            found_mask |= 4u;
        else
            return 0;
    }

    return found_mask == 7u;
}

static int mar_push_cached_helper(lua_State *L, const char *reg_key, const char *code)
{
    lua_getfield(L, LUA_REGISTRYINDEX, reg_key);
    if (lua_isfunction(L, -1))
        return 1;
    lua_pop(L, 1);
    if (luaL_loadstring(L, code) != 0) {
        lua_pop(L, 1);
        return 0;
    }
    if (lua_pcall(L, 0, 1, 0) != 0 || !lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, reg_key);
    return 1;
}

/* Reconstructs a native GC64 game.CTime() restorer closure from a legacy
** non-GC64 (LJ_FR2=0) game_CTime___persist bytecode chunk + its 7 numeric upvalues.
** Expects upval_table at stack index -1; pushes the reconstructed closure on success. */
static int mar_try_reconstruct_ctime(lua_State *L, const char *bc, size_t bc_len, size_t nups)
{
    int i;
    int upvals_idx;
    if (nups != 7 || !mar_is_legacy_ctime_bc(bc, bc_len))
        return 0;

    upvals_idx = lua_gettop(L);
    for (i = 1; i <= 7; ++i) {
        lua_rawgeti(L, upvals_idx, i);
        if (!lua_isnumber(L, -1)) {
            lua_pop(L, 1);
            return 0;
        }
        lua_pop(L, 1);
    }

    if (!mar_push_cached_helper(
            L,
            "__mar_gc64_ctime_factory",
            "return function(Y,M,D,h,m,s,ms) return function() local t = game.CTime() t:set(Y,M,D,h,m,s,ms) return t end end")) {
        return 0;
    }

    for (i = 1; i <= 7; ++i)
        lua_rawgeti(L, upvals_idx, i);

    if (lua_pcall(L, 7, 1, 0) != 0 || !lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    return 1;
}

static void mar_push_noop_closure(lua_State *L)
{
    if (!mar_push_cached_helper(L, "__mar_gc64_noop_fn", "return function() return nil end"))
        lua_pushnil(L);
}

typedef struct mar_BufBlock {
    struct mar_BufBlock *prev;
    struct mar_BufBlock *next;
    char data[1];
} mar_BufBlock;

typedef struct mar_BufTracker {
    mar_BufBlock *head;
} mar_BufTracker;

typedef struct mar_Buffer {
    size_t size;
    size_t seek;
    size_t head;
    char*  data;
    mar_BufBlock *block;
    mar_BufTracker *tracker;
} mar_Buffer;

static int mar_encode_table(lua_State *L, mar_Buffer *buf, size_t *idx);
static int mar_decode_table(lua_State *L, const char* buf, size_t len, size_t *idx);

static void buf_init(lua_State *L, mar_Buffer *buf, mar_BufTracker *tracker)
{
    mar_BufBlock *blk;
    buf->size = 128;
    buf->seek = 0;
    buf->head = 0;
    buf->data = NULL;
    buf->block = NULL;
    buf->tracker = tracker;
    blk = (mar_BufBlock*)malloc(offsetof(mar_BufBlock, data) + buf->size);
    if (!blk) luaL_error(L, "Out of memory!");
    blk->prev = NULL;
    blk->next = tracker ? tracker->head : NULL;
    if (tracker) {
        if (tracker->head) tracker->head->prev = blk;
        tracker->head = blk;
    }
    buf->block = blk;
    buf->data = blk->data;
}

static void buf_done(lua_State* L, mar_Buffer *buf)
{
    (void)L;
    if (buf->block) {
        if (buf->tracker) {
            if (buf->block->prev) buf->block->prev->next = buf->block->next;
            else buf->tracker->head = buf->block->next;
            if (buf->block->next) buf->block->next->prev = buf->block->prev;
        }
        free(buf->block);
        buf->block = NULL;
        buf->data = NULL;
    }
}

static void buf_tracker_free_all(mar_BufTracker *tracker)
{
    mar_BufBlock *cur = tracker->head;
    while (cur) {
        mar_BufBlock *next = cur->next;
        free(cur);
        cur = next;
    }
    tracker->head = NULL;
}

static int buf_write(lua_State* L, const char* str, size_t len, mar_Buffer *buf)
{
    if (len > UINT32_MAX || buf->head > UINT32_MAX - len) luaL_error(L, "buffer too long");
    if (buf->size - buf->head < len) {
        size_t needed = buf->head + len;
        size_t new_size = buf->size;
        mar_BufBlock *new_blk;
        while (new_size < needed) {
            if (new_size > (SIZE_MAX >> 1)) {
                new_size = needed;
                break;
            }
            new_size = new_size << 1;
        }
        if (new_size > SIZE_MAX - offsetof(mar_BufBlock, data)) {
            luaL_error(L, "Out of memory!");
        }
        new_blk = (mar_BufBlock*)realloc(buf->block, offsetof(mar_BufBlock, data) + new_size);
        if (!new_blk) {
            luaL_error(L, "Out of memory!");
        }
        if (buf->tracker) {
            if (new_blk->prev) new_blk->prev->next = new_blk;
            else buf->tracker->head = new_blk;
            if (new_blk->next) new_blk->next->prev = new_blk;
        }
        buf->block = new_blk;
        buf->data = new_blk->data;
        buf->size = new_size;
    }
    if (len > 0)
        memcpy(&buf->data[buf->head], str, len);
    buf->head += len;
    return 0;
}

static const char* buf_read(lua_State *L, mar_Buffer *buf, size_t *len)
{
    if (buf->seek < buf->head) {
        buf->seek = buf->head;
        *len = buf->seek;
        return buf->data;
    }
    *len = 0;
    return NULL;
}

static void mar_encode_value(lua_State *L, mar_Buffer *buf, int val, size_t *idx)
{
    size_t l;
    int val_type;
    luaL_checkstack(L, 12, "marshal.encode stack overflow");
    val_type = lua_type(L, val);
    lua_pushvalue(L, val);

    buf_write(L, (void*)&val_type, MAR_CHR, buf);
    switch (val_type) {
    case LUA_TBOOLEAN: {
        int int_val = lua_toboolean(L, -1);
        buf_write(L, (void*)&int_val, MAR_CHR, buf);
        break;
    }
    case LUA_TSTRING: {
        const char *str_val = lua_tolstring(L, -1, &l);
        buf_write(L, (void*)&l, MAR_I32, buf);
        buf_write(L, str_val, l, buf);
        break;
    }
    case LUA_TNUMBER: {
        lua_Number num_val = lua_tonumber(L, -1);
        buf_write(L, (void*)&num_val, MAR_I64, buf);
        break;
    }
    case LUA_TTABLE: {
        int tag, ref;
        lua_pushvalue(L, -1);
        lua_rawget(L, SEEN_IDX);
        if (!lua_isnil(L, -1)) {
            ref = lua_tointeger(L, -1);
            tag = MAR_TREF;
            buf_write(L, (void*)&tag, MAR_CHR, buf);
            buf_write(L, (void*)&ref, MAR_I32, buf);
            lua_pop(L, 1);
        }
        else {
            mar_Buffer rec_buf;
            lua_pop(L, 1); /* pop nil */
            if (luaL_getmetafield(L, -1, "__persist")) {
                tag = MAR_TUSR;

                lua_pushvalue(L, -2); /* table */
                lua_pushinteger(L, (lua_Integer)(*idx)++);
                lua_rawset(L, SEEN_IDX);

                lua_pushvalue(L, -2); /* self */
                lua_call(L, 1, 1);
                if (!lua_isfunction(L, -1)) {
                    luaL_error(L, "__persist must return a function");
                }

                lua_remove(L, -2); /* original table */

                lua_newtable(L);
                lua_pushvalue(L, -2); /* callback */
                lua_rawseti(L, -2, 1);

                buf_init(L, &rec_buf, buf->tracker);
                mar_encode_table(L, &rec_buf, idx);

                buf_write(L, (void*)&tag, MAR_CHR, buf);
                buf_write(L, (void*)&rec_buf.head, MAR_I32, buf);
                buf_write(L, rec_buf.data, rec_buf.head, buf);
                buf_done(L, &rec_buf);
                lua_pop(L, 1);
            }
            else {
                tag = MAR_TVAL;

                lua_pushvalue(L, -1);
                lua_pushinteger(L, (lua_Integer)(*idx)++);
                lua_rawset(L, SEEN_IDX);

                lua_pushvalue(L, -1);
                buf_init(L, &rec_buf, buf->tracker);
                mar_encode_table(L, &rec_buf, idx);
                lua_pop(L, 1);

                buf_write(L, (void*)&tag, MAR_CHR, buf);
                buf_write(L, (void*)&rec_buf.head, MAR_I32, buf);
                buf_write(L, rec_buf.data,rec_buf.head, buf);
                buf_done(L, &rec_buf);
            }
        }
        break;
    }
    case LUA_TFUNCTION: {
        int tag, ref;
        lua_pushvalue(L, -1);
        lua_rawget(L, SEEN_IDX);
        if (!lua_isnil(L, -1)) {
            ref = lua_tointeger(L, -1);
            tag = MAR_TREF;
            buf_write(L, (void*)&tag, MAR_CHR, buf);
            buf_write(L, (void*)&ref, MAR_I32, buf);
            lua_pop(L, 1);
        }
        else {
            mar_Buffer rec_buf;
            int i;
            lua_Debug ar;
            lua_pop(L, 1); /* pop nil */

            lua_pushvalue(L, -1);
            lua_getinfo(L, ">nuS", &ar);
            if (ar.what[0] != 'L') {
                luaL_error(L, "attempt to persist a C function '%s'", ar.name);
            }
            tag = MAR_TVAL;
            lua_pushvalue(L, -1);
            lua_pushinteger(L, (*idx)++);
            lua_rawset(L, SEEN_IDX);

            lua_pushvalue(L, -1);
            buf_init(L, &rec_buf, buf->tracker);
            lua_dump(L, (lua_Writer)buf_write, &rec_buf);

            buf_write(L, (void*)&tag, MAR_CHR, buf);
            buf_write(L, (void*)&rec_buf.head, MAR_I32, buf);
            buf_write(L, rec_buf.data, rec_buf.head, buf);
            buf_done(L, &rec_buf);
            lua_pop(L, 1);

            lua_newtable(L);
            for (i=1; i <= ar.nups; i++) {
                lua_getupvalue(L, -2, i);
                lua_rawseti(L, -2, i);
            }

            buf_init(L, &rec_buf, buf->tracker);
            mar_encode_table(L, &rec_buf, idx);

            buf_write(L, (void*)&rec_buf.head, MAR_I32, buf);
            buf_write(L, rec_buf.data, rec_buf.head, buf);
            buf_done(L, &rec_buf);
            lua_pop(L, 1);
        }

        break;
    }
    case LUA_TUSERDATA: {
        int tag, ref;
        lua_pushvalue(L, -1);
        lua_rawget(L, SEEN_IDX);
        if (!lua_isnil(L, -1)) {
            ref = lua_tointeger(L, -1);
            tag = MAR_TREF;
            buf_write(L, (void*)&tag, MAR_CHR, buf);
            buf_write(L, (void*)&ref, MAR_I32, buf);
            lua_pop(L, 1);
        }
        else {
            mar_Buffer rec_buf;
            lua_pop(L, 1); /* pop nil */
            if (luaL_getmetafield(L, -1, "__persist")) {
                tag = MAR_TUSR;

                lua_pushvalue(L, -2);
                lua_pushinteger(L, (*idx)++);
                lua_rawset(L, SEEN_IDX);

                lua_pushvalue(L, -2);
                lua_call(L, 1, 1);
                if (!lua_isfunction(L, -1)) {
                    luaL_error(L, "__persist must return a function");
                }
                lua_newtable(L);
                lua_pushvalue(L, -2);
                lua_rawseti(L, -2, 1);
                lua_remove(L, -2);

                buf_init(L, &rec_buf, buf->tracker);
                mar_encode_table(L, &rec_buf, idx);

                buf_write(L, (void*)&tag, MAR_CHR, buf);
                buf_write(L, (void*)&rec_buf.head, MAR_I32, buf);
		buf_write(L, rec_buf.data, rec_buf.head, buf);
		buf_done(L, &rec_buf);
            }
            else {
                luaL_error(L, "attempt to encode userdata (no __persist hook)");
            }
            lua_pop(L, 1);
        }
        break;
    }
    case LUA_TNIL: break;
    default:
        luaL_error(L, "invalid value type (%s)", lua_typename(L, val_type));
    }
    lua_pop(L, 1);
}

static int mar_encode_table(lua_State *L, mar_Buffer *buf, size_t *idx)
{
    lua_pushnil(L);
    while (lua_next(L, -2) != 0) {
        mar_encode_value(L, buf, -2, idx);
        mar_encode_value(L, buf, -1, idx);
        lua_pop(L, 1);
    }
    return 1;
}

#define mar_check_rem(n) \
    do { \
        size_t _mar_off = (size_t)((*p) - buf); \
        if (_mar_off > len || (size_t)(n) > len - _mar_off) luaL_error(L, "bad code"); \
    } while (0)

#define mar_incr_ptr(l) \
    do { mar_check_rem(l); (*p) += (l); } while (0)

#define mar_next_len(l,T) \
    do { \
        T _mar_tmp; \
        mar_check_rem(sizeof(T)); \
        memcpy(&_mar_tmp, *p, sizeof(T)); \
        (l) = _mar_tmp; \
        (*p) += sizeof(T); \
    } while (0)

static size_t mar_table_max_index(lua_State *L, int tbl_idx)
{
    size_t max_idx = 0;
    int abs_idx = tbl_idx < 0 ? lua_gettop(L) + tbl_idx + 1 : tbl_idx;
    lua_pushnil(L);
    while (lua_next(L, abs_idx) != 0) {
        if (lua_type(L, -2) == LUA_TNUMBER) {
            lua_Number n = lua_tonumber(L, -2);
            if (n >= 1.0 && n <= (lua_Number)INT32_MAX && (lua_Number)(size_t)n == n) {
                size_t k = (size_t)n;
                if (k > max_idx)
                    max_idx = k;
            }
        }
        lua_pop(L, 1);
    }
    return max_idx;
}

static void mar_decode_value
    (lua_State *L, const char *buf, size_t len, const char **p, size_t *idx)
{
    size_t l;
    char val_type;
    luaL_checkstack(L, 12, "marshal.decode stack overflow");
    mar_check_rem(MAR_CHR);
    val_type = **p;
    (*p) += MAR_CHR;
    switch (val_type) {
    case LUA_TBOOLEAN: {
        char bval;
        mar_check_rem(MAR_CHR);
        bval = **p;
        (*p) += MAR_CHR;
        lua_pushboolean(L, bval);
        break;
    }
    case LUA_TNUMBER: {
        lua_Number num_val;
        mar_check_rem(MAR_I64);
        memcpy(&num_val, *p, sizeof(lua_Number));
        (*p) += MAR_I64;
        lua_pushnumber(L, num_val);
        break;
    }
    case LUA_TSTRING: {
        const char *str_ptr;
        mar_next_len(l, uint32_t);
        mar_check_rem(l);
        str_ptr = *p;
        (*p) += l;
        lua_pushlstring(L, str_ptr, l);
        break;
    }
    case LUA_TTABLE: {
        char tag;
        mar_check_rem(MAR_CHR);
        tag = **p;
        (*p) += MAR_CHR;
        if (tag == MAR_TREF) {
            int ref;
            mar_next_len(ref, int);
            lua_rawgeti(L, SEEN_IDX, ref);
        }
        else if (tag == MAR_TVAL) {
            const char *sub;
            mar_next_len(l, uint32_t);
            mar_check_rem(l);
            sub = *p;
            (*p) += l;
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_rawseti(L, SEEN_IDX, (int)(*idx)++);
            mar_decode_table(L, sub, l, idx);
        }
        else if (tag == MAR_TUSR) {
            const char *sub;
            size_t slot_idx;
            mar_next_len(l, uint32_t);
            mar_check_rem(l);
            sub = *p;
            (*p) += l;
            slot_idx = (*idx)++;
            lua_newtable(L);
            mar_decode_table(L, sub, l, idx);
            lua_rawgeti(L, -1, 1);
            if (lua_isfunction(L, -1)) {
                lua_call(L, 0, 1);
            } else {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
            lua_remove(L, -2);
            lua_pushvalue(L, -1);
            lua_rawseti(L, SEEN_IDX, (int)slot_idx);
        }
        else {
            luaL_error(L, "bad encoded data");
        }
        break;
    }
    case LUA_TFUNCTION: {
        size_t nups;
        int i;
        mar_Buffer dec_buf;
        char tag;
        mar_check_rem(MAR_CHR);
        tag = **p;
        (*p) += MAR_CHR;
        if (tag == MAR_TREF) {
            int ref;
            mar_next_len(ref, int);
            lua_rawgeti(L, SEEN_IDX, ref);
        }
        else if (tag == MAR_TVAL) {
            const char *bc_ptr;
            const char *uv_ptr;
            size_t bc_len;
            size_t fn_seen_idx;
            int load_res;

            mar_next_len(l, uint32_t);
            mar_check_rem(l);
            bc_ptr = *p;
            bc_len = l;
            (*p) += bc_len;

            memset(&dec_buf, 0, sizeof(dec_buf));
            dec_buf.data = (char*)bc_ptr;
            dec_buf.size = bc_len;
            dec_buf.head = bc_len;
            dec_buf.seek = 0;
            load_res = lua_load(L, (lua_Reader)buf_read, &dec_buf, "=marshal");

            fn_seen_idx = (*idx)++;
            if (load_res == 0) {
                lua_pushvalue(L, -1);
                lua_rawseti(L, SEEN_IDX, (int)fn_seen_idx);
            } else {
                /* Populate placeholder so any self-referential legacy upvalue resolves cleanly. */
                mar_push_noop_closure(L);
                lua_rawseti(L, SEEN_IDX, (int)fn_seen_idx);
            }

            mar_next_len(l, uint32_t);
            mar_check_rem(l);
            uv_ptr = *p;
            (*p) += l;
            lua_newtable(L);
            mar_decode_table(L, uv_ptr, l, idx);
            nups = mar_table_max_index(L, -1);

            if (load_res == 0) {
                for (i = 1; i <= (int)nups; i++) {
                    lua_rawgeti(L, -1, i);
                    if (lua_setupvalue(L, -3, i) == NULL)
                        lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
            else {
                /* Legacy non-GC64 (LJ_FR2=0) or incompatible bytecode chunk in savegame.
                ** Reconstruct game.CTime.__persist closures losslessly from their 7 numeric
                ** upvalues (Y, M, D, h, m, s, ms), or fall back to a safe no-op closure. */
                if (!mar_try_reconstruct_ctime(L, bc_ptr, bc_len, nups))
                    mar_push_noop_closure(L);
                lua_replace(L, -3); /* replace lua_load error string */
                lua_pop(L, 1);      /* pop upvalue table */
                lua_pushvalue(L, -1);
                lua_rawseti(L, SEEN_IDX, (int)fn_seen_idx);
            }
        }
        else {
            luaL_error(L, "bad encoded data");
        }
        break;
    }
    case LUA_TUSERDATA: {
        char tag;
        mar_check_rem(MAR_CHR);
        tag = **p;
        (*p) += MAR_CHR;
        if (tag == MAR_TREF) {
            int ref;
            mar_next_len(ref, int);
            lua_rawgeti(L, SEEN_IDX, ref);
        }
        else if (tag == MAR_TUSR) {
            const char *sub;
            size_t slot_idx;
            mar_next_len(l, uint32_t);
            mar_check_rem(l);
            sub = *p;
            (*p) += l;
            slot_idx = (*idx)++;
            lua_newtable(L);
            mar_decode_table(L, sub, l, idx);
            lua_rawgeti(L, -1, 1);
            if (lua_isfunction(L, -1)) {
                lua_call(L, 0, 1);
            } else {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
            lua_remove(L, -2);
            lua_pushvalue(L, -1);
            lua_rawseti(L, SEEN_IDX, (int)slot_idx);
        }
        else if (tag == MAR_TVAL) {
            lua_pushnil(L);
        }
        else {
            luaL_error(L, "bad encoded data");
        }
        break;
    }
    case LUA_TNIL:
    case LUA_TTHREAD:
        lua_pushnil(L);
        break;
    default:
        luaL_error(L, "bad code");
    }
}

static int mar_decode_table(lua_State *L, const char* buf, size_t len, size_t *idx)
{
    const char* p;
    p = buf;
    while ((size_t)(p - buf) < len) {
        mar_decode_value(L, buf, len, &p, idx);
        mar_decode_value(L, buf, len, &p, idx);
        lua_settable(L, -3);
    }
    return 1;
}

/* Protected inner encoder: stack is [1]=value, [2]=const_tbl, [3]=SEEN_IDX, [4]=tracker lightudata. */
static int mar_encode_protected(lua_State* L)
{
    const unsigned char m = MAR_MAGIC;
    size_t idx = lua_objlen(L, 2) + 1;
    mar_BufTracker *tracker = (mar_BufTracker*)lua_touserdata(L, 4);
    mar_Buffer buf;

    buf_init(L, &buf, tracker);
    buf_write(L, (const char*)&m, 1, &buf);

    mar_encode_value(L, &buf, 1, &idx);

    lua_pushlstring(L, buf.data, buf.head);
    buf_done(L, &buf);
    return 1;
}

static int mar_encode(lua_State* L)
{
    size_t idx, len;
    int status;
    mar_BufTracker tracker;
    tracker.head = NULL;

    if (lua_isnone(L, 1)) {
        lua_pushnil(L);
    }
    if (lua_isnoneornil(L, 2)) {
        lua_newtable(L);
    }
    else if (!lua_istable(L, 2)) {
        luaL_error(L, "bad argument #2 to encode (expected table)");
    }
    lua_settop(L, 2);

    len = lua_objlen(L, 2);
    lua_pushcfunction(L, mar_encode_protected);
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_newtable(L); /* SEEN_IDX inside mar_encode_protected */
    for (idx = 1; idx <= len; idx++) {
        lua_rawgeti(L, 2, (int)idx);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        lua_pushinteger(L, (lua_Integer)idx);
        lua_rawset(L, -3);
    }
    lua_pushlightuserdata(L, &tracker);

    status = lua_pcall(L, 4, 1, 0);
    buf_tracker_free_all(&tracker);
    if (status != 0)
        return lua_error(L);

    return 1;
}

static int mar_decode(lua_State* L)
{
    size_t l, idx, len;
    const char *p;
    const char *s = luaL_checklstring(L, 1, &l);

    if (l < 1) luaL_error(L, "bad header");
    if (*(unsigned char *)s++ != MAR_MAGIC) luaL_error(L, "bad magic");
    l -= 1;

    if (lua_isnoneornil(L, 2)) {
        lua_newtable(L);
    }
    else if (!lua_istable(L, 2)) {
        luaL_error(L, "bad argument #2 to decode (expected table)");
    }
    lua_settop(L, 2);

    len = lua_objlen(L, 2);
    lua_newtable(L);
    for (idx = 1; idx <= len; idx++) {
        lua_rawgeti(L, 2, idx);
        lua_rawseti(L, SEEN_IDX, idx);
    }

    p = s;
    mar_decode_value(L, s, l, &p, &idx);

    lua_remove(L, SEEN_IDX);
    lua_remove(L, 2);

    return 1;
}

static int mar_clone(lua_State* L)
{
    mar_encode(L);
    lua_replace(L, 1);
    mar_decode(L);
    return 1;
}

static const struct luaL_Reg R[] =
{
    {"encode",      mar_encode},
    {"decode",      mar_decode},
    {"clone",       mar_clone},
    {NULL,	    NULL},
};

int luaopen_marshal(lua_State *L)
{
    //lua_newtable(L);
    //luaL_register(L, NULL, R);
		luaL_register(L, "marshal", R);
    return 1;
}

