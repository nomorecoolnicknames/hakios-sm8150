#!/usr/bin/env python3
"""
apply_f45_02_mac13_polish.py -- 2-pass idempotent patcher for Task F45-02
(macOS 13.4 Ventura Aqua Desktop Polish: Wallpaper T5+T6 + System.keychain + BT Heartbeat)

Targets (all optional CLI flags; pass any subset):
  --ul-root DIR    macOS userland tree (e.g., f44-work/f10-mac-ul/):
                     * tools/mesa/air/{air_intrinsics.c,air_private.h,air_to_nir.c,nir_air.h}
                       (T5 resource_constants + fc_defined_cast + T6 scratch_objects)
                     * hakios-metal/{include/hakios-metal/compiler.hpp,
                       include/hakios-metal/hakios_metal.h,src/c_api.cpp,src/compiler.cpp,Makefile}
                       (T5+T6 compiler switches 0x10/0x20/0x40/0x80, wave128 compute,
                       argumentBufferLayoutConstants, tools/mesa/air header precedence;
                       preserves 100% of F43_09 cache + F44_03 CompilerGateF44)
                     * userland/src/HakiosMetalCA.m
                       (T5 1024-entry function-constant extractor fixing VTMTSComputeFunction
                       202-FC desktop wallpaper decode, NSData *_fsConstants merged cleanly
                       with F44_03 gHmF44SpecCache & F44_03_PIPELINE_SIG_HASH)
  --wifi-up FILE   vayu_wifi_up_mac13.c:
                     * Bug #1B: create /Users/<user>/Library/Application Support{/Dock}
                     * Bug #2A: create /Library/Keychains + /private/var/db, and opt-in
                       macos_syskc_init=1 native /usr/sbin/systemkeychain -C -f bootstrap
  --bt-dt FILE     iokit/Kernel/vayu.bt.dt.cpp:
                     * Bug #3: upgrade F44-04 heartbeat to thread_call_t + thread_call_cancel_wait,
                       1000 ms initial delay (vayu_bt_hb_init_ms) + 10000 ms period (vayu_bt_hb_ms),
                       PID & multi-tick (#1..#4, every 16th) logging, IODataQueueMemory init on
                       0xfe/0xff shared pages, fixed mode 3 OSNotificationHeader64
                       (type=160, reference[1]=0, reference[2]=refCon), and mode 4 ring enqueue.
  --check          Dry-run: validate anchors/sentinels and report pending hunks without writing.

Every hunk is sentinel-guarded, verified unique before applying, and every modified C/C++/ObjC
file is brace-balance checked before writing.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import List, Tuple


def check_c_braces(src: str, label: str) -> Tuple[bool, str]:
    """Verify balanced {}, (), [] outside strings, char literals, and comments."""
    stack: List[Tuple[str, int]] = []
    pairs = {"}": "{", ")": "(", "]": "["}
    i = 0
    n = len(src)
    line = 1
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            nl = src.find("\n", i + 2)
            if nl < 0:
                break
            line += 1
            i = nl + 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            end = src.find("*/", i + 2)
            if end < 0:
                return False, f"{label}: unterminated block comment starting at line {line}"
            line += src.count("\n", i, end + 2)
            i = end + 2
            continue
        if c in ('"', "'"):
            q = c
            i += 1
            while i < n:
                ch = src[i]
                if ch == "\\":
                    if i + 1 < n and src[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if ch == "\n":
                    line += 1
                if ch == q:
                    i += 1
                    break
                i += 1
            continue
        if c in "{([":
            stack.append((c, line))
        elif c in "})]":
            if not stack or stack[-1][0] != pairs[c]:
                got = stack[-1] if stack else ("<empty>", 0)
                return False, f"{label}:{line}: mismatched '{c}' (top={got})"
            stack.pop()
        i += 1
    if stack:
        return False, f"{label}: unclosed delimiters: {stack[-5:]}"
    return True, "OK"


class Hunk:
    def __init__(self, name: str, sentinel: str, old: str, new: str) -> None:
        self.name = name
        self.sentinel = sentinel
        self.old = old
        self.new = new


def apply_hunks(
    path: Path,
    hunks: List[Hunk],
    check_only: bool,
    brace_check: bool = True,
) -> Tuple[int, int]:
    """Return (applied_or_pending, already_present). Raises RuntimeError on anchor mismatch."""
    text = path.read_text(encoding="utf-8")
    pending = 0
    already = 0
    for h in hunks:
        if h.sentinel in text:
            already += 1
            continue
        cnt = text.count(h.old)
        if cnt != 1:
            raise RuntimeError(
                f"{path}: hunk '{h.name}' expected 1 match for anchor, found {cnt}"
            )
        text = text.replace(h.old, h.new, 1)
        pending += 1
    if brace_check:
        ok, msg = check_c_braces(text, str(path))
        if not ok:
            raise RuntimeError(f"Brace check failed after patching {path}: {msg}")
    if pending > 0 and not check_only:
        path.write_text(text, encoding="utf-8")
    return pending, already


# =============================================================================
# Bug #1A: Mesa AIR (tools/mesa/air/*) -- T5 + T6
# =============================================================================

def hunks_air_intrinsics() -> List[Hunk]:
    return [
        Hunk(
            "air_intrinsics_atomic_inactive",
            "intrinsic: atomic access to an inactive resource",
            """   struct air_ptr p = pv->ptr;

   bool shared = !strcmp(where, "local");""",
            """   struct air_ptr p = pv->ptr;

   if (p.class == AIR_PTR_INACTIVE)
      return air_error(c, "intrinsic: atomic access to an inactive resource");

   bool shared = !strcmp(where, "local");""",
        ),
        Hunk(
            "air_intrinsics_tex_inactive",
            "intrinsic: access to an inactive resource",
            """   struct air_val *v = air_get(c, in->operands[operand]);
   if (!v)
      return false;
   if (v->kind != AIR_VAL_PTR || v->ptr.class != want)""",
            """   struct air_val *v = air_get(c, in->operands[operand]);
   if (!v)
      return false;
   if (v->kind == AIR_VAL_PTR && v->ptr.class == AIR_PTR_INACTIVE)
      return air_error(c, "intrinsic: access to an inactive resource");
   if (v->kind != AIR_VAL_PTR || v->ptr.class != want)""",
        ),
    ]


def hunks_air_private() -> List[Hunk]:
    return [
        Hunk(
            "air_private_ptr_inactive",
            "AIR_PTR_INACTIVE,",
            """enum air_ptr_class {
   AIR_PTR_NONE,
   AIR_PTR_UBO,""",
            """enum air_ptr_class {
   AIR_PTR_NONE,
   AIR_PTR_INACTIVE,      /* conditional resource: no binding; dereferencing is an error */
   AIR_PTR_UBO,""",
        ),
        Hunk(
            "air_private_ptr_scratch",
            "struct air_scratch_object *scratch; /* allocation provenance",
            """   const struct air_type *pointee;   /* for sizes, and for loads without a type */
};""",
            """   const struct air_type *pointee;   /* for sizes, and for loads without a type */
   struct air_scratch_object *scratch; /* allocation provenance, only with scratch_objects */
};""",
        ),
        Hunk(
            "air_private_argbuf_inactive",
            "   bool read, write;\n   bool inactive;",
            """   unsigned addrspace;
   bool read, write;
   const char *name, *type_name;""",
            """   unsigned addrspace;
   bool read, write;
   bool inactive;
   const char *name, *type_name;""",
        ),
        Hunk(
            "air_private_global_plan_scratch",
            "      bool has_offset;\n      struct air_scratch_object *scratch;",
            """      unsigned offset;      /* bytes, when has_offset */
      bool has_offset;
      bool skip;            /* llvm.* lists, and anything that failed */""",
            """      unsigned offset;      /* bytes, when has_offset */
      bool has_offset;
      struct air_scratch_object *scratch;
      bool skip;            /* llvm.* lists, and anything that failed */""",
        ),
        Hunk(
            "air_private_ctx_fields",
            "struct air_scratch_object *scratch_objects;",
            """      bool known;
      uint64_t bits;
      unsigned bit_size;
   } *global_plan;""",
            """      bool known;
      uint64_t bits;
      unsigned bit_size;
   } *global_plan, *interface_globals;

   unsigned interface_texture_end, interface_sampler_end;

   struct air_scratch_object *scratch_objects;
   bool scratch_unknown;""",
        ),
    ]


def hunks_nir_air() -> List[Hunk]:
    return [
        Hunk(
            "nir_air_t5_t6_options",
            "bool resource_constants;",
            """   /* Promote provably byte-addressed private scratch after AIR inlining. */
   bool scratch_ssa;
};""",
            """   /* Promote provably byte-addressed private scratch after AIR inlining. */
   bool scratch_ssa;

   /* (metal_cc bit 4) promote constant accesses per private allocation. */
   bool scratch_objects;

   /* (metal_cc bit 7) a static initializer's air.is_function_constant_defined is asked of the constant through a
    * pointer cast too (a bitcast of the i32/float constant's pointer to i8*), as the body's own translation answers it;
    * without it such a constant counts as never supplied. */
   bool fc_defined_cast;

   /* (metal_cc bit 6) specialize resource predicates and indices before binding. */
   bool resource_constants;
};""",
        ),
    ]


def hunks_air_to_nir() -> List[Hunk]:
    return [
        Hunk(
            "air_to_nir_fwd_decls",
            "static void evaluate_interface_globals(struct air_ctx *c);",
            """static struct air_global_plan *foldable_global_plan(struct air_ctx *c,
                                                    const struct air_value *v);
static const char *function_constant_decl(struct air_ctx *c, unsigned index,""",
            """static struct air_global_plan *foldable_global_plan(struct air_ctx *c,
                                                    const struct air_value *v);
static int sinit_cast_global(const struct air_ctx *c, const struct air_value *v);
static void evaluate_interface_globals(struct air_ctx *c);
static const char *function_constant_decl(struct air_ctx *c, unsigned index,""",
        ),
        Hunk(
            "air_to_nir_const_addrspacecast",
            "c->options->fc_defined_cast && k->expr_sub == AIR_CAST_ADDRSPACECAST",
            """      if (k->expr_op == AIR_OP_CAST && k->expr_sub == AIR_CAST_BITCAST &&
          k->base.type->kind == AIR_TYPE_POINTER)
         return air_get(c, k->operands[0]);""",
            """      if (k->expr_op == AIR_OP_CAST &&
          (k->expr_sub == AIR_CAST_BITCAST ||
           (c->options && c->options->fc_defined_cast && k->expr_sub == AIR_CAST_ADDRSPACECAST)) &&
          k->base.type->kind == AIR_TYPE_POINTER)
         return air_get(c, k->operands[0]);""",
        ),
        Hunk(
            "air_to_nir_scratch_objects_helpers",
            "promote_scratch_objects(struct air_ctx *c)",
            """   return true;
}

/* -- memory ------------------------------------------------------------- */""",
            """   return true;
}

/* Keep allocation provenance until all AIR bodies have been translated. A
 * dynamic access keeps only its allocation in memory. Use the widest common
 * 8/16/32-bit cell layout, preserving overlaps, vector padding and bitcasts.
 * Shader temporaries let a static initializer and its callers share a cell;
 * they become function locals and SSA after inlining.
 */
struct air_scratch_object {
   struct air_scratch_object *next;
   unsigned offset;
   uint64_t size;
   unsigned cell_bits;
   bool blocked;
   struct air_scratch_access {
      struct air_scratch_access *next;
      nir_intrinsic_instr *in;
   } *accesses;
};

static struct air_scratch_object *
new_scratch_object(struct air_ctx *c, unsigned offset, uint64_t size)
{
   if (!c->options || !c->options->scratch_objects)
      return NULL;
   struct air_scratch_object *obj = rzalloc(c->mem_ctx, struct air_scratch_object);
   obj->offset = offset;
   obj->size = size;
   obj->cell_bits = 32;
   obj->blocked = !size || size > 16384;
   obj->next = c->scratch_objects;
   c->scratch_objects = obj;
   return obj;
}

static void
scratch_access(struct air_ctx *c, struct air_ptr ptr, nir_intrinsic_instr *in)
{
   if (!c->options || !c->options->scratch_objects)
      return;
   struct air_scratch_object *obj = ptr.scratch;
   if (!obj) {
      c->scratch_unknown = true;
      return;
   }
   bool load = in->intrinsic == nir_intrinsic_load_scratch;
   nir_def *val = load ? &in->def : in->src[0].ssa;
   uint64_t at;
   if (val->bit_size != 8 && val->bit_size != 16 &&
       val->bit_size != 32 && val->bit_size != 64) {
      obj->blocked = true;
      return;
   }
   obj->cell_bits = MIN2(obj->cell_bits, MIN2(val->bit_size, MIN2(nir_intrinsic_align_mul(in), 4) * 8));
   bool constant = uint_const(c, in->src[load ? 0 : 1].ssa, &at);
   while (obj->cell_bits > 8 &&
          ((obj->offset | (constant ? at : 0)) & (obj->cell_bits / 8 - 1)))
      obj->cell_bits /= 2;
   unsigned size = val->num_components * (val->bit_size / 8);
   if (constant &&
       (at < obj->offset || at - obj->offset >= obj->size ||
        size > obj->size - (at - obj->offset))) {
      /* A cast/GEP outside its allocation can alias another object. */
      c->scratch_unknown = true;
      return;
   }
   struct air_scratch_access *a = rzalloc(c->mem_ctx, struct air_scratch_access);
   a->in = in;
   a->next = obj->accesses;
   obj->accesses = a;
}

static void
scratch_escape(struct air_ptr ptr)
{
   if (ptr.scratch)
      ptr.scratch->blocked = true;
}

static bool
promote_scratch_objects(struct air_ctx *c)
{
   if (c->scratch_unknown)
      return false;
   bool progress = false;
   unsigned remaining = 0;
   for (struct air_scratch_object *obj = c->scratch_objects; obj; obj = obj->next) {
      if (obj->blocked) {
         remaining = MAX2(remaining, obj->offset + obj->size);
         continue;
      }
      unsigned stride = obj->cell_bits / 8;
      const struct glsl_type *cell_type = obj->cell_bits == 32 ? glsl_uint_type() :
                                          obj->cell_bits == 16 ? glsl_uint16_t_type() : glsl_uint8_t_type();
      nir_variable *cells = nir_variable_create(
         c->nir, nir_var_shader_temp,
         glsl_array_type(cell_type, DIV_ROUND_UP(obj->size, stride), stride), "air_scratch_object");
      for (struct air_scratch_access *a = obj->accesses; a; a = a->next) {
         nir_intrinsic_instr *in = a->in;
         bool load = in->intrinsic == nir_intrinsic_load_scratch;
         nir_def *val = load ? &in->def : in->src[0].ssa;
         nir_builder b = nir_builder_at(nir_before_instr(&in->instr));
         nir_def *comps[NIR_MAX_VEC_COMPONENTS];
         nir_def *index = nir_iadd_imm(&b, in->src[load ? 0 : 1].ssa, -obj->offset);
         index = nir_ushr_imm(&b, index, util_logbase2(stride));
         unsigned width = val->bit_size / obj->cell_bits;
         for (unsigned i = 0; i < val->num_components; i++) {
            if (!load && !(nir_intrinsic_write_mask(in) & BITFIELD_BIT(i)))
               continue;
            nir_def *lanes[8];
            nir_def *unpacked = load ? NULL : nir_unpack_bits(&b, nir_channel(&b, val, i), obj->cell_bits);
            for (unsigned j = 0; j < width; j++) {
               nir_deref_instr *cell = nir_build_deref_array(&b, nir_build_deref_var(&b, cells),
                                                            nir_iadd_imm(&b, index, i * width + j));
               if (load)
                  lanes[j] = nir_load_deref(&b, cell);
               else
                  nir_store_deref(&b, cell, nir_channel(&b, unpacked, j), 1);
            }
            if (load)
               comps[i] = nir_pack_bits(&b, nir_vec(&b, lanes, width), val->bit_size);
         }
         if (load)
            nir_def_rewrite_uses(&in->def, nir_vec(&b, comps, val->num_components));
         nir_instr_remove(&in->instr);
         nir_metadata_preserve(b.impl, nir_metadata_control_flow);
      }
      progress = true;
   }
   if (progress)
      c->nir->scratch_size = remaining;
   return progress;
}

/* -- memory ------------------------------------------------------------- */""",
        ),
        Hunk(
            "air_to_nir_load_ptr_inactive_and_scratch",
            "instruction: load through an inactive resource",
            """   switch (ptr.class) {
   case AIR_PTR_UBO:
      res = nir_load_ubo(&c->b, comps, bits, nir_imm_int(&c->b, ptr.binding), off,
                         .align_mul = align, .align_offset = 0, .range_base = 0, .range = ~0);
      break;
   case AIR_PTR_SSBO:
      res = nir_load_ssbo(&c->b, comps, bits, nir_imm_int(&c->b, ptr.binding), off,
                          .align_mul = align, .align_offset = 0);
      break;
   case AIR_PTR_SHARED:
      res = nir_load_shared(&c->b, comps, bits, off, .base = 0, .align_mul = align);
      break;
   case AIR_PTR_SCRATCH:
      res = nir_load_scratch(&c->b, comps, bits, off, .align_mul = align);
      break;""",
            """   switch (ptr.class) {
   case AIR_PTR_INACTIVE:
      air_error(c, "instruction: load through an inactive resource");
      return NULL;
   case AIR_PTR_UBO:
      res = nir_load_ubo(&c->b, comps, bits, nir_imm_int(&c->b, ptr.binding), off,
                         .align_mul = align, .align_offset = 0, .range_base = 0, .range = ~0);
      break;
   case AIR_PTR_SSBO:
      res = nir_load_ssbo(&c->b, comps, bits, nir_imm_int(&c->b, ptr.binding), off,
                          .align_mul = align, .align_offset = 0);
      break;
   case AIR_PTR_SHARED:
      res = nir_load_shared(&c->b, comps, bits, off, .base = 0, .align_mul = align);
      break;
   case AIR_PTR_SCRATCH:
      res = nir_load_scratch(&c->b, comps, bits, off, .align_mul = align);
      scratch_access(c, ptr, nir_instr_as_intrinsic(res->parent_instr));
      break;""",
        ),
        Hunk(
            "air_to_nir_store_ptr_inactive_and_scratch",
            "instruction: store through an inactive resource",
            """   nir_def *off = ptr_offset(c, ptr);
   switch (ptr.class) {
   case AIR_PTR_SSBO:
      nir_store_ssbo(&c->b, value, nir_imm_int(&c->b, ptr.binding), off,
                     .write_mask = BITFIELD_MASK(comps), .align_mul = align);
      return true;
   case AIR_PTR_SHARED:
      nir_store_shared(&c->b, value, off, .base = 0, .write_mask = BITFIELD_MASK(comps),
                       .align_mul = align);
      return true;
   case AIR_PTR_SCRATCH:
      nir_store_scratch(&c->b, value, off, .align_mul = align,
                        .write_mask = BITFIELD_MASK(comps));
      return true;""",
            """   nir_def *off = ptr_offset(c, ptr);
   switch (ptr.class) {
   case AIR_PTR_INACTIVE:
      return air_error(c, "instruction: store through an inactive resource");
   case AIR_PTR_SSBO:
      nir_store_ssbo(&c->b, value, nir_imm_int(&c->b, ptr.binding), off,
                     .write_mask = BITFIELD_MASK(comps), .align_mul = align);
      return true;
   case AIR_PTR_SHARED:
      nir_store_shared(&c->b, value, off, .base = 0, .write_mask = BITFIELD_MASK(comps),
                       .align_mul = align);
      return true;
   case AIR_PTR_SCRATCH: {
      nir_intrinsic_instr *in = nir_store_scratch(&c->b, value, off, .align_mul = align,
                                                 .write_mask = BITFIELD_MASK(comps));
      scratch_access(c, ptr, in);
      return true;
   }""",
        ),
        Hunk(
            "air_to_nir_interface_int_and_resource_index",
            "interface_int(struct air_ctx *c, const struct air_md *node",
            """static bool
md_key_int(const struct air_md *node, const char *key, uint64_t *out)
{
   int i = md_key(node, key);
   return i >= 0 && md_int(node, i + 1, out);
}

/* the operand after the key, when it is a nested node: the shape Apple uses for""",
            """static bool
md_key_int(const struct air_md *node, const char *key, uint64_t *out)
{
   int i = md_key(node, key);
   return i >= 0 && md_int(node, i + 1, out);
}

static const char *md_key_str(const struct air_md *node, const char *key);

/* Interface values are evaluated without assigning any resource or scratch slot. */
static bool
interface_int(struct air_ctx *c, const struct air_md *node, unsigned i, uint64_t *out)
{
   if (md_int(node, i, out))
      return true;
   if (!c->interface_globals || !node || i >= node->num_ops || !node->ops[i] ||
       node->ops[i]->kind != AIR_MD_VALUE)
      return false;
   int gi = sinit_cast_global(c, node->ops[i]->value);
   if (gi < 0 || !c->interface_globals[gi].known)
      return false;
   *out = c->interface_globals[gi].bits;
   return true;
}

static bool
resource_index(struct air_ctx *c, const struct air_md *node, uint64_t *out)
{
   if (!c->options || !c->options->resource_constants) {
      md_key_int(node, "air.location_index", out);
      return true;
   }
   int i = md_key(node, "air.location_index");
   if (i >= 0 && interface_int(c, node, i + 1, out) && *out <= UINT32_MAX)
      return true;
   const char *name = md_key_str(node, "air.arg_name");
   return air_error(c, "interface: argument %s has unknown air.location_index",
                    name ? name : "unnamed");
}

/* the operand after the key, when it is a nested node: the shape Apple uses for""",
        ),
        Hunk(
            "air_to_nir_resource_active",
            "resource_active(struct air_ctx *c, const struct air_md *node, bool *active)",
            """static const struct air_named_md *
named_md(const struct air_module *m, const char *name)
{
   for (unsigned i = 0; i < m->num_named_md; i++)
      if (!strcmp(m->named_md[i].name, name))
         return &m->named_md[i];
   return NULL;
}

/* -- stage -------------------------------------------------------------- */""",
            """static const struct air_named_md *
named_md(const struct air_module *m, const char *name)
{
   for (unsigned i = 0; i < m->num_named_md; i++)
      if (!strcmp(m->named_md[i].name, name))
         return &m->named_md[i];
   return NULL;
}

static bool
resource_active(struct air_ctx *c, const struct air_md *node, bool *active)
{
   *active = true;
   if (!c->options || !c->options->resource_constants ||
       md_key(node, "air.function_constant") < 0)
      return true;
   const struct air_md *fc = md_key_node(node, "air.function_constant");
   uint64_t pred;
   if (!interface_int(c, fc, 0, &pred)) {
      const char *name = md_key_str(node, "air.arg_name");
      return air_error(c, "interface: argument %s has unknown air.function_constant",
                       name ? name : "unnamed");
   }
   *active = pred != 0;
   return true;
}

/* -- stage -------------------------------------------------------------- */""",
        ),
        Hunk(
            "air_to_nir_add_resource_bounds",
            "has resource index %u, past %u slots",
            """static struct air_resource *
add_resource(struct air_ctx *c, enum air_resource_kind kind, unsigned index, unsigned size,
             bool read, bool write, unsigned param, const struct air_md *node)
{
   struct air_shader_info *info = c->info;
   info->resources = reralloc(c->mem_ctx, info->resources, struct air_resource,""",
            """static struct air_resource *
add_resource(struct air_ctx *c, enum air_resource_kind kind, unsigned index, unsigned size,
             bool read, bool write, unsigned param, const struct air_md *node)
{
   struct air_shader_info *info = c->info;
   if (c->options && c->options->resource_constants &&
       (kind == AIR_RESOURCE_TEXTURE || kind == AIR_RESOURCE_IMAGE || kind == AIR_RESOURCE_SAMPLER) &&
       index >= AIR_MAX_TEXTURES) {
      const char *name = md_key_str(node, "air.arg_name");
      air_error(c, "interface: argument %s has resource index %u, past %u slots",
                name ? name : "unnamed", index, AIR_MAX_TEXTURES);
      return NULL;
   }
   info->resources = reralloc(c->mem_ctx, info->resources, struct air_resource,""",
        ),
        Hunk(
            "air_to_nir_argbuf_members_active",
            "      if (active && (mli < 0 || !(c->options && c->options->resource_constants",
            """      int mli = md_key(desc, "air.location_index");
      uint64_t mid = 0, mspan = 1;
      if (mli < 0 || !md_int(desc, mli + 1, &mid))
         return air_error(c, "interface: member %s of the argument buffer %s has no "
                             "air.location_index", mname,
                          ab->name ? ab->name : "unnamed");""",
            """      int mli = md_key(desc, "air.location_index");
      uint64_t mid = 0, mspan = 1;
      bool active;
      if (!resource_active(c, desc, &active))
         return false;
      if (active && (mli < 0 || !(c->options && c->options->resource_constants
                                   ? resource_index(c, desc, &mid) : md_int(desc, mli + 1, &mid))))
         return air_error(c, "interface: member %s of the argument buffer %s has no "
                             "air.location_index", mname,
                          ab->name ? ab->name : "unnamed");""",
        ),
        Hunk(
            "air_to_nir_argbuf_member_inactive_flag",
            ".inactive = !active,",
            """      ab->members[n] = (struct air_argbuf_member) {
         .offset = off, .kind = rk, .metal_id = (unsigned)mid, .index = ~0u,
         .addrspace = addrspace, .read = read, .write = write,""",
            """      ab->members[n] = (struct air_argbuf_member) {
         .offset = off, .kind = rk, .metal_id = (unsigned)mid, .index = ~0u,
         .inactive = !active,
         .addrspace = addrspace, .read = read, .write = write,""",
        ),
        Hunk(
            "air_to_nir_translate_argbuf_index",
            "? resource_index(c, node, &set_index) : md_int(node, li + 1, &set_index)))",
            """   int li = md_key(node, "air.location_index");
   uint64_t set_index = 0, span = 1, size = 0;
   if (li < 0 || !md_int(node, li + 1, &set_index))
      return air_error(c, "interface: an argument buffer (%s) with no air.location_index",""",
            """   int li = md_key(node, "air.location_index");
   uint64_t set_index = 0, span = 1, size = 0;
   if (li < 0 || !(c->options && c->options->resource_constants
                     ? resource_index(c, node, &set_index) : md_int(node, li + 1, &set_index)))
      return air_error(c, "interface: an argument buffer (%s) with no air.location_index",""",
        ),
        Hunk(
            "air_to_nir_allocate_argbuf_skip_inactive",
            "         if (m->inactive)\n            continue;",
            """      for (unsigned k = 0; k < ab->num_members; k++) {
         struct air_argbuf_member *m = &ab->members[k];
         switch (m->kind) {""",
            """      for (unsigned k = 0; k < ab->num_members; k++) {
         struct air_argbuf_member *m = &ab->members[k];
         if (m->inactive)
            continue;
         switch (m->kind) {""",
        ),
        Hunk(
            "air_to_nir_argbuf_load_inactive",
            "instruction: access to inactive argument-buffer member",
            """      return NULL;
   }

   /* A number read out of the set rather than a descriptor: Metal's""",
            """      return NULL;
   }

   if (m->inactive) {
      air_error(c, "instruction: access to inactive argument-buffer member %s of %s",
                m->name ? m->name : "unnamed", abname);
      return NULL;
   }

   /* A number read out of the set rather than a descriptor: Metal's""",
        ),
        Hunk(
            "air_to_nir_translate_input_resources",
            "Keep fixed API index holes when choosing the frontend's synthetic slots.",
            """   /* resources */
   if (md_key(node, "air.buffer") >= 0) {
      uint64_t as = 0, index = 0, size = 0;
      /* AIR before 2.4 (MapKit's Clear::clear_vertex, Metal 2.3 for iOS 14)
       * writes no air.address_space on a buffer: the parameter's own pointer
       * type is then the only statement of it, and it is the same fact -- the
       * key, where present, restates the address space of that pointer.
       */
      if (!md_key_int(node, "air.address_space", &as) && t->kind == AIR_TYPE_POINTER)
         as = t->addrspace;
      md_key_int(node, "air.location_index", &index);
      md_key_int(node, "air.buffer_size", &size);
      bool read = md_key(node, "air.read") >= 0 || md_key(node, "air.read_write") >= 0;
      bool write = md_key(node, "air.write") >= 0 || md_key(node, "air.read_write") >= 0;

      struct air_ptr p = { .binding = index, .pointee = t->elem };
      enum air_resource_kind rk;
      switch (as) {
      case 1: p.class = AIR_PTR_SSBO; rk = AIR_RESOURCE_DEVICE_BUFFER; break;
      case 2: p.class = AIR_PTR_UBO; rk = AIR_RESOURCE_CONSTANT_BUFFER; break;
      case 3:
         p.class = AIR_PTR_SHARED;
         rk = AIR_RESOURCE_THREADGROUP_BUFFER;
         /* a threadgroup argument is sized at dispatch, so it can only go
          * after everything whose size is known here: the module's static
          * threadgroup arrays, which plan_globals lays out from offset 0. Its
          * base is set once they are (below plan_globals). At base 0 it would
          * share its bytes with the first of them. One is all the corpus uses;
          * a second would start where the first's runtime length ends, which
          * only the runtime knows, and is refused.
          */
         if (index != 0)
            return air_error(c, "interface: a second threadgroup buffer (index %u)",
                             (unsigned)index);
         c->tg_param_plus1 = param + 1;
         break;
      default:
         return air_error(c, "interface: a buffer in address space %u", (unsigned)as);
      }
      add_resource(c, rk, index, size, read, write, param, node);
      c->params[param] = air_val_ptr(c, p);
      return true;
   }

   if (md_key(node, "air.indirect_buffer") >= 0)
      return translate_argument_buffer(c, node, param);

   if (md_key(node, "air.texture") >= 0) {
      uint64_t index = 0;
      md_key_int(node, "air.location_index", &index);
      bool sample = md_key(node, "air.sample") >= 0;
      bool read = md_key(node, "air.read") >= 0;
      bool write = md_key(node, "air.write") >= 0 || md_key(node, "air.read_write") >= 0;
      /* A texture the shader writes is an image to Gallium, with its own
       * binding space; one it only samples or reads is a sampler view.
       */
      struct air_ptr p = {
         .class = AIR_PTR_TEXTURE,
         .binding = index,
         .is_image = write,
      };
      add_resource(c, write ? AIR_RESOURCE_IMAGE : AIR_RESOURCE_TEXTURE, index, 0,
                   sample || read, write, param, node);
      c->params[param] = air_val_ptr(c, p);
      return true;
   }

   if (md_key(node, "air.sampler") >= 0) {
      uint64_t index = 0;
      md_key_int(node, "air.location_index", &index);""",
            """   /* resources */
   bool resource = md_key(node, "air.buffer") >= 0 || md_key(node, "air.texture") >= 0 ||
                   md_key(node, "air.sampler") >= 0 || md_key(node, "air.indirect_buffer") >= 0;
   /* Keep fixed API index holes when choosing the frontend's synthetic slots. */
   uint64_t fixed_index;
   if (resource && c->options && c->options->resource_constants &&
       md_key_int(node, "air.location_index", &fixed_index) && fixed_index < AIR_MAX_TEXTURES) {
      if (md_key(node, "air.texture") >= 0)
         c->interface_texture_end = MAX2(c->interface_texture_end, (unsigned)fixed_index + 1);
      if (md_key(node, "air.sampler") >= 0)
         c->interface_sampler_end = MAX2(c->interface_sampler_end, (unsigned)fixed_index + 1);
   }
   bool active;
   if (resource && !resource_active(c, node, &active))
      return false;
   if (resource && !active) {
      c->params[param] = air_val_ptr(c, (struct air_ptr) {
         .class = md_key(node, "air.buffer") >= 0 ? AIR_PTR_NONE : AIR_PTR_INACTIVE,
         .pointee = t->elem,
      });
      return true;
   }
   if (md_key(node, "air.buffer") >= 0) {
      uint64_t as = 0, index = 0, size = 0;
      /* AIR before 2.4 (MapKit's Clear::clear_vertex, Metal 2.3 for iOS 14)
       * writes no air.address_space on a buffer: the parameter's own pointer
       * type is then the only statement of it, and it is the same fact -- the
       * key, where present, restates the address space of that pointer.
       */
      if (!md_key_int(node, "air.address_space", &as) && t->kind == AIR_TYPE_POINTER)
         as = t->addrspace;
      if (!resource_index(c, node, &index))
         return false;
      md_key_int(node, "air.buffer_size", &size);
      bool read = md_key(node, "air.read") >= 0 || md_key(node, "air.read_write") >= 0;
      bool write = md_key(node, "air.write") >= 0 || md_key(node, "air.read_write") >= 0;

      struct air_ptr p = { .binding = index, .pointee = t->elem };
      enum air_resource_kind rk;
      switch (as) {
      case 1: p.class = AIR_PTR_SSBO; rk = AIR_RESOURCE_DEVICE_BUFFER; break;
      case 2: p.class = AIR_PTR_UBO; rk = AIR_RESOURCE_CONSTANT_BUFFER; break;
      case 3:
         p.class = AIR_PTR_SHARED;
         rk = AIR_RESOURCE_THREADGROUP_BUFFER;
         /* a threadgroup argument is sized at dispatch, so it can only go
          * after everything whose size is known here: the module's static
          * threadgroup arrays, which plan_globals lays out from offset 0. Its
          * base is set once they are (below plan_globals). At base 0 it would
          * share its bytes with the first of them. One is all the corpus uses;
          * a second would start where the first's runtime length ends, which
          * only the runtime knows, and is refused.
          */
         if (index != 0)
            return air_error(c, "interface: a second threadgroup buffer (index %u)",
                             (unsigned)index);
         c->tg_param_plus1 = param + 1;
         break;
      default:
         return air_error(c, "interface: a buffer in address space %u", (unsigned)as);
      }
      add_resource(c, rk, index, size, read, write, param, node);
      c->params[param] = air_val_ptr(c, p);
      return true;
   }

   if (md_key(node, "air.indirect_buffer") >= 0)
      return translate_argument_buffer(c, node, param);

   if (md_key(node, "air.texture") >= 0) {
      uint64_t index = 0;
      if (!resource_index(c, node, &index))
         return false;
      bool sample = md_key(node, "air.sample") >= 0;
      bool read = md_key(node, "air.read") >= 0;
      bool write = md_key(node, "air.write") >= 0 || md_key(node, "air.read_write") >= 0;
      /* A texture the shader writes is an image to Gallium, with its own
       * binding space; one it only samples or reads is a sampler view.
       */
      struct air_ptr p = {
         .class = AIR_PTR_TEXTURE,
         .binding = index,
         .is_image = write,
      };
      add_resource(c, write ? AIR_RESOURCE_IMAGE : AIR_RESOURCE_TEXTURE, index, 0,
                   sample || read, write, param, node);
      c->params[param] = air_val_ptr(c, p);
      return true;
   }

   if (md_key(node, "air.sampler") >= 0) {
      uint64_t index = 0;
      if (!resource_index(c, node, &index))
         return false;""",
        ),
        Hunk(
            "air_to_nir_translate_cast_addrspacecast",
            "c->options->fc_defined_cast && in->sub == AIR_CAST_ADDRSPACECAST",
            """   if (in->sub == AIR_CAST_BITCAST && dt->kind == AIR_TYPE_POINTER) {
      struct air_val *v = air_get(c, in->operands[0]);""",
            """   if ((in->sub == AIR_CAST_BITCAST ||
        (c->options && c->options->fc_defined_cast && in->sub == AIR_CAST_ADDRSPACECAST)) &&
       dt->kind == AIR_TYPE_POINTER) {
      struct air_val *v = air_get(c, in->operands[0]);""",
        ),
        Hunk(
            "air_to_nir_alloca_scratch_object",
            ".scratch = new_scratch_object(c, c->scratch_size, size),",
            """         .class = AIR_PTR_SCRATCH,
         .offset = nir_imm_int(&c->b, c->scratch_size),
         .pointee = in->aux_type,
      };
      c->scratch_size += size;""",
            """         .class = AIR_PTR_SCRATCH,
         .offset = nir_imm_int(&c->b, c->scratch_size),
         .pointee = in->aux_type,
         .scratch = new_scratch_object(c, c->scratch_size, size),
      };
      c->scratch_size += size;""",
        ),
        Hunk(
            "air_to_nir_phi_escape_1",
            "scratch_escape(v->ptr);",
            """                                      ? "itself a pointer chosen at run time"
                                      : "not a resolved pointer");
      if (!first)
         first = v;""",
            """                                      ? "itself a pointer chosen at run time"
                                      : "not a resolved pointer");
      scratch_escape(v->ptr);
      if (!first)
         first = v;""",
        ),
        Hunk(
            "air_to_nir_phi_escape_2",
            "scratch_escape(ov->ptr);",
            """                  return air_error(c, "instruction: a phi of pointers whose operand over "
                                      "an edge names another resource, so which one it is "
                                      "depends on the path taken");
               val = ov->ptr.offset ? nir_u2u32(&c->b, ov->ptr.offset) : nir_imm_int(&c->b, 0);""",
            """                  return air_error(c, "instruction: a phi of pointers whose operand over "
                                      "an edge names another resource, so which one it is "
                                      "depends on the path taken");
               scratch_escape(ov->ptr);
               val = ov->ptr.offset ? nir_u2u32(&c->b, ov->ptr.offset) : nir_imm_int(&c->b, 0);""",
        ),
        Hunk(
            "air_to_nir_null_tex_slot",
            "int highest = (int)c->interface_texture_end - 1;",
            """   struct air_shader_info *info = c->info;
   int highest = -1;
   for (unsigned i = 0; i < info->num_resources; i++) {""",
            """   struct air_shader_info *info = c->info;
   int highest = (int)c->interface_texture_end - 1;
   for (unsigned i = 0; i < info->num_resources; i++) {""",
        ),
        Hunk(
            "air_to_nir_plan_globals_sampler_and_scratch",
            "unsigned next = c->interface_sampler_end;",
            """         unsigned next = 0;
         for (unsigned k = 0; k < c->info->num_resources; k++)
            if (c->info->resources[k].kind == AIR_RESOURCE_SAMPLER)
               next = MAX2(next, c->info->resources[k].index + 1);""",
            """         unsigned next = c->interface_sampler_end;
         for (unsigned k = 0; k < c->info->num_resources; k++)
            if (c->info->resources[k].kind == AIR_RESOURCE_SAMPLER)
               next = MAX2(next, c->info->resources[k].index + 1);""",
        ),
        Hunk(
            "air_to_nir_plan_globals_scratch_alloc",
            "pl->scratch = new_scratch_object(c, c->scratch_size, air_type_alloc_size(",
            """         pl->class = AIR_PTR_SCRATCH;
         pl->offset = c->scratch_size;
         pl->has_offset = true;
         c->scratch_size += air_type_alloc_size(c->m, g->value_type);""",
            """         pl->class = AIR_PTR_SCRATCH;
         pl->offset = c->scratch_size;
         pl->has_offset = true;
         pl->scratch = new_scratch_object(c, c->scratch_size, air_type_alloc_size(c->m, g->value_type));
         c->scratch_size += air_type_alloc_size(c->m, g->value_type);""",
        ),
        Hunk(
            "air_to_nir_materialise_global_scratch",
            "         .class = pl->class,\n         .scratch = pl->scratch,",
            """      struct air_ptr p = {
         .pointee = g->value_type,
         .class = pl->class,
         .binding = pl->binding,""",
            """      struct air_ptr p = {
         .pointee = g->value_type,
         .class = pl->class,
         .scratch = pl->scratch,
         .binding = pl->binding,""",
        ),
        Hunk(
            "air_to_nir_sinit_cast_and_eval",
            "evaluate_interface_globals(struct air_ctx *c)\n{",
            """static const struct air_constant_value *
sinit_function_constant(const struct air_ctx *c, int gi)
{
   if (gi < 0 || c->global_plan[gi].class != AIR_PTR_FUNCTION_CONSTANT)
      return NULL;
   for (unsigned i = 0; c->options && i < c->options->num_constants; i++)
      if (c->options->constants[i].index == c->global_plan[gi].binding)
         return &c->options->constants[i];
   return NULL;
}

static bool
sinit_get(const struct sinit_val *vals, unsigned nvals, const struct air_value *v, uint64_t *out)
{
   if (!v || !v->type || v->type->kind != AIR_TYPE_INT || v->type->bits > 64)
      return false;
   if (v->kind == AIR_VALUE_CONSTANT) {
      const struct air_constant *k = air_value_as_constant(v);
      if (k && k->ckind == AIR_CONST_INT) {
         *out = sinit_mask(v->type->bits, k->u);
         return true;
      }
      if (k && k->ckind == AIR_CONST_NULL) {
         *out = 0;
         return true;
      }
      return false;     /* undef, poison, an expression: not a number */
   }
   if (v->kind == AIR_VALUE_INSTRUCTION && v->id < nvals && vals[v->id].known) {
      *out = vals[v->id].v;
      return true;
   }
   return false;
}

static bool
sinit_cmp(unsigned pred, unsigned bits, uint64_t a, uint64_t b, bool *out)
{
   const int64_t sa = sinit_sext(bits, a), sb = sinit_sext(bits, b);
   switch (pred) {
   case AIR_ICMP_EQ:  *out = a == b; return true;
   case AIR_ICMP_NE:  *out = a != b; return true;
   case AIR_ICMP_UGT: *out = a > b; return true;
   case AIR_ICMP_UGE: *out = a >= b; return true;
   case AIR_ICMP_ULT: *out = a < b; return true;
   case AIR_ICMP_ULE: *out = a <= b; return true;
   case AIR_ICMP_SGT: *out = sa > sb; return true;
   case AIR_ICMP_SGE: *out = sa >= sb; return true;
   case AIR_ICMP_SLT: *out = sa < sb; return true;
   case AIR_ICMP_SLE: *out = sa <= sb; return true;
   default: return false;
   }
}

static bool
sinit_binop(unsigned op, unsigned bits, uint64_t a, uint64_t b, uint64_t *out)
{
   switch (op) {
   case AIR_BINOP_ADD: *out = a + b; break;
   case AIR_BINOP_SUB: *out = a - b; break;
   case AIR_BINOP_MUL: *out = a * b; break;
   case AIR_BINOP_AND: *out = a & b; break;
   case AIR_BINOP_OR:  *out = a | b; break;
   case AIR_BINOP_XOR: *out = a ^ b; break;
   case AIR_BINOP_UDIV: if (!b) return false; *out = a / b; break;
   case AIR_BINOP_UREM: if (!b) return false; *out = a % b; break;
   case AIR_BINOP_SHL:  if (b >= bits) return false; *out = a << b; break;
   case AIR_BINOP_LSHR: if (b >= bits) return false; *out = a >> b; break;
   case AIR_BINOP_ASHR: if (b >= bits) return false; *out = (uint64_t)(sinit_sext(bits, a) >> b); break;
   default: return false;    /* the signed divisions: not in an initializer of function constants yet */
   }
   *out = sinit_mask(bits, *out);
   return true;
}

static void
fold_static_initializer(struct air_ctx *c, const struct air_function *f)
{
   /* (an instruction's number continues the module's values, so it is not below f->num_values) */
   unsigned nvals = 1;
   const unsigned nglobals = MAX2(c->m->num_globals, 1);
   for (unsigned bi = 0; bi < f->num_blocks; bi++)
      for (unsigned ii = 0; ii < f->blocks[bi].num_insts; ii++)
         nvals = MAX2(nvals, f->blocks[bi].insts[ii]->base.id + 1);
   struct sinit_val *vals = rzalloc_array(c->mem_ctx, struct sinit_val, nvals);
   struct sinit_val *stored = rzalloc_array(c->mem_ctx, struct sinit_val, nglobals);
   bool *written = rzalloc_array(c->mem_ctx, bool, nglobals);
   const struct air_block *blk = f->num_blocks ? &f->blocks[0] : NULL, *prev = NULL;
   unsigned steps = 0;
   bool done = false;

   if (!c->global_plan || !vals || !stored || !written)
      return;
   while (blk && !done) {
      const struct air_block *next = NULL;
      for (unsigned ii = 0; ii < blk->num_insts && !next && !done; ii++) {
         const struct air_inst *in = blk->insts[ii];
         const struct air_type *rt = in->base.type;
         const unsigned bits = rt && rt->kind == AIR_TYPE_INT ? rt->bits : 0;
         struct sinit_val r = { false, 0 };
         uint64_t a, b;
         bool t;

         if (++steps > (1u << 20))
            return;                     /* a loop: not an initializer of constants */
         switch (in->op) {
         case AIR_OP_PHI:
            for (unsigned p = 0; p < in->num_targets && p < in->num_operands; p++) {
               if (in->targets[p] == prev) {
                  r.known = sinit_get(vals, nvals, in->operands[p], &r.v);
                  break;
               }
            }
            break;
         case AIR_OP_BINOP:
            r.known = bits && in->num_operands == 2 && sinit_get(vals, nvals, in->operands[0], &a) &&
                      sinit_get(vals, nvals, in->operands[1], &b) && sinit_binop(in->sub, bits, a, b, &r.v);
            break;
         case AIR_OP_CMP:
            if (bits == 1 && in->num_operands == 2 && in->operands[0]->type &&
                in->operands[0]->type->kind == AIR_TYPE_INT && sinit_get(vals, nvals, in->operands[0], &a) &&
                sinit_get(vals, nvals, in->operands[1], &b) &&
                sinit_cmp(in->sub, in->operands[0]->type->bits, a, b, &t)) {
               r.known = true;
               r.v = t;
            }
            break;
         case AIR_OP_CAST:
            if (bits && in->num_operands == 1 && sinit_get(vals, nvals, in->operands[0], &a)) {
               const unsigned from = in->operands[0]->type->bits;
               if (in->sub == AIR_CAST_ZEXT || in->sub == AIR_CAST_TRUNC || in->sub == AIR_CAST_BITCAST) {
                  r.known = true;
                  r.v = sinit_mask(bits, a);
               } else if (in->sub == AIR_CAST_SEXT) {
                  r.known = true;
                  r.v = sinit_mask(bits, (uint64_t)sinit_sext(from, a));
               }
            }
            break;
         case AIR_OP_SELECT:
            if (bits && in->num_operands == 3 && sinit_get(vals, nvals, in->operands[0], &a))
               r.known = sinit_get(vals, nvals, in->operands[a & 1 ? 1 : 2], &r.v);
            break;
         case AIR_OP_FREEZE:
            r.known = bits && in->num_operands == 1 && sinit_get(vals, nvals, in->operands[0], &r.v);
            break;
         case AIR_OP_LOAD: {
            const int gi = sinit_global_index(c, in->operands[0]);
            const struct air_constant_value *fc = sinit_function_constant(c, gi);
            if (!bits || gi < 0)
               break;
            if (fc) {
               r.known = true;
               r.v = sinit_mask(bits, fc->bits);
            } else if (written[gi]) {
               r = stored[gi];
            }
            break;
         }
         case AIR_OP_STORE: {
            if (in->num_operands != 2)
               return;
            const int gi = sinit_global_index(c, in->operands[1]);
            if (gi < 0) {
               /* into a member of a variable (CoreAnimation's FragmentShaderConfig): the variable is written, and
                * what a load of it would read is not followed here -- unknown, as any value not computed is */
               const int base = sinit_base_global(c, in->operands[1], 8);
               if (base < 0)
                  return;               /* through a pointer that is not a variable: what it reaches is not known */
               written[base] = true;
               stored[base].known = false;
               break;
            }
            written[gi] = true;
            stored[gi].known = sinit_get(vals, nvals, in->operands[0], &stored[gi].v);
            break;
         }
         case AIR_OP_CALL: {
            const struct air_value *callee = in->operands[0];
            const char *name = callee && callee->kind == AIR_VALUE_FUNCTION ? callee->name : NULL;
            if (!name || strncmp(name, "air.", 4))
               return;                  /* the module's own code: it may store anything */
            if (!strncmp(name, "air.normalize_function_constant_predicate.", 42) && bits &&
                in->num_operands == 2 && sinit_get(vals, nvals, in->operands[1], &a)) {
               r.known = true;
               r.v = a != 0;
            } else if (!strcmp(name, "air.is_function_constant_defined") && bits && in->num_operands == 2) {
               const struct air_constant_value *fc =
                  sinit_function_constant(c, sinit_global_index(c, in->operands[1]));
               r.known = true;
               r.v = fc && fc->supplied;
            }
            break;
         }
         case AIR_OP_BR:
            if (in->num_targets == 1) {
               next = in->targets[0];
            } else if (in->num_targets == 2 && in->num_operands >= 1 &&
                       sinit_get(vals, nvals, in->operands[0], &a)) {
               next = in->targets[a & 1 ? 0 : 1];
            } else {
               return;                  /* a branch on what is not known */
            }
            break;
         case AIR_OP_SWITCH:
            if (in->num_targets < 1 || !sinit_get(vals, nvals, in->operands[0], &a))
               return;
            next = in->targets[0];
            for (unsigned k = 1; k < in->num_targets && k < in->num_operands; k++) {
               if (sinit_get(vals, nvals, in->operands[k], &b) && b == a) {
                  next = in->targets[k];
                  break;
               }
            }
            break;
         case AIR_OP_RET:
            done = true;
            break;
         default:
            break;                      /* not an integer operation: its value is not known */
         }
         if (in->base.id < nvals && in->base.kind == AIR_VALUE_INSTRUCTION)
            vals[in->base.id] = r;
      }
      if (!next && !done)
         return;                        /* a block without a terminator, or unreachable */
      prev = blk;
      blk = next;
   }
   if (!done)
      return;
   for (unsigned gi = 0; gi < c->m->num_globals; gi++) {
      struct air_global_plan *pl = &c->global_plan[gi];
      if (!pl->fold || !written[gi] || !stored[gi].known || pl->known)
         continue;
      pl->known = true;
      pl->bits = stored[gi].v;
      pl->bit_size = air_nir_bit_size(c, c->m->globals[gi]->value_type);
   }
}""",
            """/* Pointer casts and zero GEPs preserve the base; an offset into a variable does not. */
static int
sinit_cast_global(const struct air_ctx *c, const struct air_value *v)
{
   for (unsigned depth = 0; v && depth < 16; depth++) {
      const int gi = sinit_global_index(c, v);
      if (gi >= 0)
         return gi;
      const struct air_constant *k = air_value_as_constant(v);
      const struct air_inst *in = v->kind == AIR_VALUE_INSTRUCTION
                                    ? (const struct air_inst *)v : NULL;
      if ((!k || k->ckind != AIR_CONST_EXPR) && !in)
         return -1;
      unsigned op = in ? in->op : k->expr_op;
      unsigned sub = in ? in->sub : k->expr_sub;
      unsigned n = in ? in->num_operands : k->num_operands;
      if (!n)
         return -1;
      if (op == AIR_OP_GEP) {
         for (unsigned i = 1; i < n; i++) {
            uint64_t index;
            if (!air_const_uint(in ? in->operands[i] : k->operands[i], &index) || index != 0)
               return -1;
         }
      } else if (op != AIR_OP_CAST ||
                 (sub != AIR_CAST_BITCAST && sub != AIR_CAST_ADDRSPACECAST)) {
         return -1;
      }
      v = in ? in->operands[0] : k->operands[0];
   }
   return -1;
}

static const struct air_constant_value *
sinit_function_constant(const struct air_ctx *c, int gi)
{
   if (gi < 0 || c->global_plan[gi].class != AIR_PTR_FUNCTION_CONSTANT)
      return NULL;
   for (unsigned i = 0; c->options && i < c->options->num_constants; i++)
      if (c->options->constants[i].index == c->global_plan[gi].binding)
         return &c->options->constants[i];
   return NULL;
}

static bool sinit_cmp(unsigned pred, unsigned bits, uint64_t a, uint64_t b, bool *out);
static bool sinit_binop(unsigned op, unsigned bits, uint64_t a, uint64_t b, uint64_t *out);

static bool
sinit_get_depth(const struct air_ctx *c, const struct sinit_val *vals, unsigned nvals,
                const struct air_value *v, uint64_t *out, unsigned depth)
{
   if (!depth)
      return false;
   if (!v || !v->type || v->type->kind != AIR_TYPE_INT || v->type->bits > 64)
      return false;
   if (v->kind == AIR_VALUE_CONSTANT) {
      const struct air_constant *k = air_value_as_constant(v);
      if (k && k->ckind == AIR_CONST_INT) {
         *out = sinit_mask(v->type->bits, k->u);
         return true;
      }
      if (k && k->ckind == AIR_CONST_NULL) {
         *out = 0;
         return true;
      }
      if (k && k->ckind == AIR_CONST_EXPR && c->options && c->options->fc_defined_cast) {
         uint64_t a, b;
         unsigned bits = v->type->bits;
         if (!k->num_operands ||
             !sinit_get_depth(c, vals, nvals, k->operands[0], &a, depth - 1))
            return false;
         switch (k->expr_op) {
         case AIR_OP_CAST:
            if (k->expr_sub == AIR_CAST_SEXT)
               *out = sinit_mask(bits, (uint64_t)sinit_sext(k->operands[0]->type->bits, a));
            else if (k->expr_sub == AIR_CAST_ZEXT || k->expr_sub == AIR_CAST_TRUNC ||
                     k->expr_sub == AIR_CAST_BITCAST)
               *out = sinit_mask(bits, a);
            else
               return false;
            return true;
         case AIR_OP_SELECT:
            return k->num_operands == 3 &&
                   sinit_get_depth(c, vals, nvals, k->operands[a & 1 ? 1 : 2], out, depth - 1);
         case AIR_OP_BINOP:
         case AIR_OP_CMP:
            if (k->num_operands != 2 ||
                !sinit_get_depth(c, vals, nvals, k->operands[1], &b, depth - 1))
               return false;
            if (k->expr_op == AIR_OP_BINOP)
               return sinit_binop(k->expr_sub, bits, a, b, out);
            bool result;
            if (!sinit_cmp(k->expr_sub, k->operands[0]->type->bits, a, b, &result))
               return false;
            *out = result;
            return true;
         default:
            break;
         }
      }
      return false;     /* undef, poison, or an unsupported expression */
   }
   if (v->kind == AIR_VALUE_INSTRUCTION && v->id < nvals && vals[v->id].known) {
      *out = vals[v->id].v;
      return true;
   }
   return false;
}

static bool
sinit_get(const struct air_ctx *c, const struct sinit_val *vals, unsigned nvals,
          const struct air_value *v, uint64_t *out)
{
   return sinit_get_depth(c, vals, nvals, v, out, 16);
}

static bool
sinit_cmp(unsigned pred, unsigned bits, uint64_t a, uint64_t b, bool *out)
{
   const int64_t sa = sinit_sext(bits, a), sb = sinit_sext(bits, b);
   switch (pred) {
   case AIR_ICMP_EQ:  *out = a == b; return true;
   case AIR_ICMP_NE:  *out = a != b; return true;
   case AIR_ICMP_UGT: *out = a > b; return true;
   case AIR_ICMP_UGE: *out = a >= b; return true;
   case AIR_ICMP_ULT: *out = a < b; return true;
   case AIR_ICMP_ULE: *out = a <= b; return true;
   case AIR_ICMP_SGT: *out = sa > sb; return true;
   case AIR_ICMP_SGE: *out = sa >= sb; return true;
   case AIR_ICMP_SLT: *out = sa < sb; return true;
   case AIR_ICMP_SLE: *out = sa <= sb; return true;
   default: return false;
   }
}

static bool
sinit_binop(unsigned op, unsigned bits, uint64_t a, uint64_t b, uint64_t *out)
{
   switch (op) {
   case AIR_BINOP_ADD: *out = a + b; break;
   case AIR_BINOP_SUB: *out = a - b; break;
   case AIR_BINOP_MUL: *out = a * b; break;
   case AIR_BINOP_AND: *out = a & b; break;
   case AIR_BINOP_OR:  *out = a | b; break;
   case AIR_BINOP_XOR: *out = a ^ b; break;
   case AIR_BINOP_UDIV: if (!b) return false; *out = a / b; break;
   case AIR_BINOP_UREM: if (!b) return false; *out = a % b; break;
   case AIR_BINOP_SHL:  if (b >= bits) return false; *out = a << b; break;
   case AIR_BINOP_LSHR: if (b >= bits) return false; *out = a >> b; break;
   case AIR_BINOP_ASHR: if (b >= bits) return false; *out = (uint64_t)(sinit_sext(bits, a) >> b); break;
   default: return false;    /* the signed divisions: not in an initializer of function constants yet */
   }
   *out = sinit_mask(bits, *out);
   return true;
}

static bool
fold_static_initializer(struct air_ctx *c, const struct air_function *f)
{
   /* (an instruction's number continues the module's values, so it is not below f->num_values) */
   unsigned nvals = 1;
   const unsigned nglobals = MAX2(c->m->num_globals, 1);
   for (unsigned bi = 0; bi < f->num_blocks; bi++)
      for (unsigned ii = 0; ii < f->blocks[bi].num_insts; ii++)
         nvals = MAX2(nvals, f->blocks[bi].insts[ii]->base.id + 1);
   struct sinit_val *vals = rzalloc_array(c->mem_ctx, struct sinit_val, nvals);
   struct sinit_val *stored = rzalloc_array(c->mem_ctx, struct sinit_val, nglobals);
   bool *written = rzalloc_array(c->mem_ctx, bool, nglobals);
   const struct air_block *blk = f->num_blocks ? &f->blocks[0] : NULL, *prev = NULL;
   unsigned steps = 0;
   bool done = false;

   if (!c->global_plan || !vals || !stored || !written)
      return false;
   while (blk && !done) {
      const struct air_block *next = NULL;
      for (unsigned ii = 0; ii < blk->num_insts && !next && !done; ii++) {
         const struct air_inst *in = blk->insts[ii];
         const struct air_type *rt = in->base.type;
         const unsigned bits = rt && rt->kind == AIR_TYPE_INT ? rt->bits : 0;
         struct sinit_val r = { false, 0 };
         uint64_t a, b;
         bool t;

         if (++steps > (1u << 20))
            return false;                     /* a loop: not an initializer of constants */
         switch (in->op) {
         case AIR_OP_PHI:
            for (unsigned p = 0; p < in->num_targets && p < in->num_operands; p++) {
               if (in->targets[p] == prev) {
                  r.known = sinit_get(c, vals, nvals, in->operands[p], &r.v);
                  break;
               }
            }
            break;
         case AIR_OP_BINOP:
            r.known = bits && in->num_operands == 2 && sinit_get(c, vals, nvals, in->operands[0], &a) &&
                      sinit_get(c, vals, nvals, in->operands[1], &b) && sinit_binop(in->sub, bits, a, b, &r.v);
            break;
         case AIR_OP_CMP:
            if (bits == 1 && in->num_operands == 2 && in->operands[0]->type &&
                in->operands[0]->type->kind == AIR_TYPE_INT && sinit_get(c, vals, nvals, in->operands[0], &a) &&
                sinit_get(c, vals, nvals, in->operands[1], &b) &&
                sinit_cmp(in->sub, in->operands[0]->type->bits, a, b, &t)) {
               r.known = true;
               r.v = t;
            }
            break;
         case AIR_OP_CAST:
            if (bits && in->num_operands == 1 && sinit_get(c, vals, nvals, in->operands[0], &a)) {
               const unsigned from = in->operands[0]->type->bits;
               if (in->sub == AIR_CAST_ZEXT || in->sub == AIR_CAST_TRUNC || in->sub == AIR_CAST_BITCAST) {
                  r.known = true;
                  r.v = sinit_mask(bits, a);
               } else if (in->sub == AIR_CAST_SEXT) {
                  r.known = true;
                  r.v = sinit_mask(bits, (uint64_t)sinit_sext(from, a));
               }
            }
            break;
         case AIR_OP_SELECT:
            if (bits && in->num_operands == 3 && sinit_get(c, vals, nvals, in->operands[0], &a))
               r.known = sinit_get(c, vals, nvals, in->operands[a & 1 ? 1 : 2], &r.v);
            break;
         case AIR_OP_FREEZE:
            r.known = bits && in->num_operands == 1 && sinit_get(c, vals, nvals, in->operands[0], &r.v);
            break;
         case AIR_OP_LOAD: {
            const int gi = c->options && c->options->fc_defined_cast
                              ? sinit_cast_global(c, in->operands[0])
                              : sinit_global_index(c, in->operands[0]);
            const struct air_constant_value *fc = sinit_function_constant(c, gi);
            if (!bits || gi < 0)
               break;
            if (fc) {
               r.known = true;
               r.v = sinit_mask(bits, fc->bits);
            } else if (written[gi]) {
               r = stored[gi];
            } else if (c->interface_globals == c->global_plan && c->global_plan[gi].known) {
               r.known = true;
               r.v = sinit_mask(bits, c->global_plan[gi].bits);
            }
            break;
         }
         case AIR_OP_STORE: {
            if (in->num_operands != 2)
               return false;
            const int gi = c->options && c->options->fc_defined_cast
                              ? sinit_cast_global(c, in->operands[1])
                              : sinit_global_index(c, in->operands[1]);
            if (gi < 0) {
               /* into a member of a variable (CoreAnimation's FragmentShaderConfig): the variable is written, and
                * what a load of it would read is not followed here -- unknown, as any value not computed is */
               const int base = sinit_base_global(c, in->operands[1], 8);
               if (base < 0)
                  return false;               /* through a pointer that is not a variable: what it reaches is not known */
               written[base] = true;
               stored[base].known = false;
               break;
            }
            written[gi] = true;
            stored[gi].known = sinit_get(c, vals, nvals, in->operands[0], &stored[gi].v);
            if (c->options && c->options->fc_defined_cast &&
                in->operands[0]->type != c->m->globals[gi]->value_type)
               stored[gi].known = false;
            break;
         }
         case AIR_OP_CALL: {
            const struct air_value *callee = in->operands[0];
            const char *name = callee && callee->kind == AIR_VALUE_FUNCTION ? callee->name : NULL;
            if (!name || strncmp(name, "air.", 4))
               return false;                  /* the module's own code: it may store anything */
            if (!strncmp(name, "air.normalize_function_constant_predicate.", 42) && bits &&
                in->num_operands == 2 && sinit_get(c, vals, nvals, in->operands[1], &a)) {
               r.known = true;
               r.v = a != 0;
            } else if (!strcmp(name, "air.is_function_constant_defined") && bits && in->num_operands == 2) {
               int gi = c->options && c->options->fc_defined_cast
                           ? sinit_cast_global(c, in->operands[1])
                           : sinit_global_index(c, in->operands[1]);
               const struct air_constant_value *fc = sinit_function_constant(c, gi);
               r.known = !(c->options && c->options->fc_defined_cast) ||
                         (gi >= 0 && c->global_plan[gi].class == AIR_PTR_FUNCTION_CONSTANT);
               r.v = fc && fc->supplied;
            }
            break;
         }
         case AIR_OP_BR:
            if (in->num_targets == 1) {
               next = in->targets[0];
            } else if (in->num_targets == 2 && in->num_operands >= 1 &&
                       sinit_get(c, vals, nvals, in->operands[0], &a)) {
               next = in->targets[a & 1 ? 0 : 1];
            } else {
               return false;                  /* a branch on what is not known */
            }
            break;
         case AIR_OP_SWITCH:
            if (in->num_targets < 1 || !sinit_get(c, vals, nvals, in->operands[0], &a))
               return false;
            next = in->targets[0];
            for (unsigned k = 1; k < in->num_targets && k < in->num_operands; k++) {
               if (sinit_get(c, vals, nvals, in->operands[k], &b) && b == a) {
                  next = in->targets[k];
                  break;
               }
            }
            break;
         case AIR_OP_RET:
            done = true;
            break;
         default:
            break;                      /* not an integer operation: its value is not known */
         }
         if (in->base.id < nvals && in->base.kind == AIR_VALUE_INSTRUCTION)
            vals[in->base.id] = r;
      }
      if (!next && !done)
         return false;                        /* a block without a terminator, or unreachable */
      prev = blk;
      blk = next;
   }
   if (!done)
      return false;
   for (unsigned gi = 0; gi < c->m->num_globals; gi++) {
      struct air_global_plan *pl = &c->global_plan[gi];
      if (c->interface_globals == c->global_plan && pl->fold && written[gi])
         pl->known = false;
      if (!pl->fold || !written[gi] || !stored[gi].known || pl->known)
         continue;
      pl->known = true;
      pl->bits = stored[gi].v;
      pl->bit_size = air_nir_bit_size(c, c->m->globals[gi]->value_type);
   }
   return true;
}

static void
evaluate_interface_globals(struct air_ctx *c)
{
   struct air_ctx eval = *c;
   eval.global_plan = rzalloc_array(c->mem_ctx, struct air_global_plan,
                                    MAX2(c->m->num_globals, 1));
   eval.interface_globals = eval.global_plan;
   for (unsigned i = 0; i < c->m->num_globals; i++) {
      const struct air_global *g = c->m->globals[i];
      struct air_global_plan *pl = &eval.global_plan[i];
      int idx = g->externally_initialized ? function_constant_index(c, g) : -1;
      if (idx >= 0) {
         pl->class = AIR_PTR_FUNCTION_CONSTANT;
         pl->binding = idx;
      } else if (g->value_type && g->value_type->kind == AIR_TYPE_INT &&
                 g->value_type->bits <= 64) {
         pl->fold = true;
         if (g->is_const && g->init)
            pl->known = air_const_uint(g->init, &pl->bits);
      }
   }
   for (unsigned i = 0; i < c->m->num_functions; i++) {
      const struct air_function *f = c->m->functions[i];
      if (!f->is_declaration && f->section && !strcmp(f->section, "air.static_init") &&
          !fold_static_initializer(&eval, f)) {
         for (unsigned gi = 0; gi < c->m->num_globals; gi++)
            eval.global_plan[gi].known = false;
         break;
      }
   }
   c->interface_globals = eval.global_plan;
}""",
        ),
        Hunk(
            "air_to_nir_eval_interface_call",
            "if (options && options->resource_constants)\n      evaluate_interface_globals(&c);",
            """   c.info->stage = stage;
   c.info->entry_point = fn->base.name;

   /* the outputs: fields of the returned struct, in order.""",
            """   c.info->stage = stage;
   c.info->entry_point = fn->base.name;

   if (options && options->resource_constants)
      evaluate_interface_globals(&c);

   /* the outputs: fields of the returned struct, in order.""",
        ),
        Hunk(
            "air_to_nir_promote_scratch_call",
            "bool scratch_promoted = options && options->scratch_objects && promote_scratch_objects(&c);",
            """      return c.nir;
   }

   nir_lower_goto_ifs(c.nir);""",
            """      return c.nir;
   }

   bool scratch_promoted = options && options->scratch_objects && promote_scratch_objects(&c);

   nir_lower_goto_ifs(c.nir);""",
        ),
        Hunk(
            "air_to_nir_scratch_promoted_opt_loop",
            "   if (scratch_promoted) {\n      nir_lower_global_vars_to_local(c.nir);",
            """   if (options && options->scratch_ssa) {
      if (promote_byte_scratch(c.nir)) {""",
            """   if (scratch_promoted) {
      nir_lower_global_vars_to_local(c.nir);
      bool progress;
      do {
         nir_copy_prop(c.nir);
         progress = nir_opt_constant_folding(c.nir);
         progress |= nir_lower_vars_to_ssa(c.nir);
         progress |= nir_opt_algebraic(c.nir);
         progress |= nir_opt_dead_cf(c.nir);
         progress |= nir_opt_if(c.nir, nir_opt_if_optimize_phi_true_false);
         progress |= nir_opt_loop(c.nir);
         progress |= nir_opt_loop_unroll(c.nir);
         progress |= nir_opt_dce(c.nir);
      } while (progress);
      /* Indices can become constant only after another object's stores fold.
       * Still-indirect objects return to scratch using Mesa's native layout. */
      nir_lower_vars_to_scratch(c.nir, nir_var_function_temp, 0,
                                glsl_get_natural_size_align_bytes,
                                glsl_get_natural_size_align_bytes);
   }

   if (options && options->scratch_ssa) {
      if (promote_byte_scratch(c.nir)) {""",
        ),
    ]


# =============================================================================
# Bug #1A: hakios-metal/* (T5 + T6 on top of F43-09 + F44-03)
# =============================================================================

def hunks_compiler_hpp() -> List[Hunk]:
    return [
        Hunk(
            "compiler_hpp_argbuf_constants",
            "argumentBufferLayoutConstants(",
            """struct FunctionConstant {
    uint32_t index;
    uint64_t bits;
};
using FunctionConstants = std::vector<FunctionConstant>;""",
            """struct FunctionConstant {
    uint32_t index;
    uint64_t bits;
};
using FunctionConstants = std::vector<FunctionConstant>;

bool argumentBufferLayoutConstants(const void* bitcode, size_t size, uint32_t set,
    std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why, const FunctionConstants& constants);""",
        ),
    ]


def hunks_hakios_metal_h() -> List[Hunk]:
    return [
        Hunk(
            "hakios_metal_h_argbuf_constants",
            "hakios_metal_argument_buffer_layout_constants(",
            """int hakios_metal_argument_buffer_layout(const void *bitcode, size_t size, unsigned set, unsigned *ids, unsigned *offsets, unsigned max);""",
            """int hakios_metal_argument_buffer_layout(const void *bitcode, size_t size, unsigned set, unsigned *ids, unsigned *offsets, unsigned max);
/* The specialized function's active members (metal_cc=0x40). */
int hakios_metal_argument_buffer_layout_constants(const void *bitcode, size_t size, unsigned set,
    unsigned *ids, unsigned *offsets, unsigned max, const hakios_metal_constant *constants, unsigned count);""",
        ),
    ]


def hunks_c_api_cpp() -> List[Hunk]:
    return [
        Hunk(
            "c_api_cpp_argbuf_constants",
            "hakios_metal_argument_buffer_layout_constants(",
            """int hakios_metal_argument_buffer_layout(const void* bitcode, size_t size, unsigned set, unsigned* ids, unsigned* offsets, unsigned max) {
    std::vector<std::pair<uint32_t, uint32_t>> members;
    std::string why;
    if (!argumentBufferLayout(bitcode, size, set, &members, &why)) {
        failed(why);
        return -1;
    }""",
            """int hakios_metal_argument_buffer_layout(const void* bitcode, size_t size, unsigned set, unsigned* ids, unsigned* offsets, unsigned max) {
    return hakios_metal_argument_buffer_layout_constants(bitcode, size, set, ids, offsets, max, nullptr, 0);
}

int hakios_metal_argument_buffer_layout_constants(const void* bitcode, size_t size, unsigned set,
    unsigned* ids, unsigned* offsets, unsigned max, const hakios_metal_constant* constants, unsigned count) {
    std::vector<std::pair<uint32_t, uint32_t>> members;
    std::string why;
    if (!argumentBufferLayoutConstants(bitcode, size, set, &members, &why, constantsOf(constants, count))) {
        failed(why);
        return -1;
    }""",
        ),
    ]


def hunks_compiler_cpp() -> List[Hunk]:
    return [
        Hunk(
            "compiler_cpp_stub_argbuf_constants",
            "bool argumentBufferLayoutConstants(const void* bitcode, size_t size, uint32_t set,\n    std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why, const FunctionConstants&)",
            """bool argumentBufferLayout(const void*, size_t, uint32_t, std::vector<std::pair<uint32_t, uint32_t>>*, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return false;
}""",
            """bool argumentBufferLayout(const void*, size_t, uint32_t, std::vector<std::pair<uint32_t, uint32_t>>*, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return false;
}
bool argumentBufferLayoutConstants(const void* bitcode, size_t size, uint32_t set,
    std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why, const FunctionConstants&) {
    return argumentBufferLayout(bitcode, size, set, members, why);
}""",
        ),
        Hunk(
            "compiler_cpp_t5_t6_switches",
            "constexpr uint32_t kCcFcDefinedCast = 1u << 7;",
            """constexpr uint32_t kCcNullSample = 1u << 0;
constexpr uint32_t kCcDeadScratch = 1u << 1;
constexpr uint32_t kCcScratchSsa = 1u << 2;""",
            """constexpr uint32_t kCcNullSample = 1u << 0;
constexpr uint32_t kCcDeadScratch = 1u << 1;
constexpr uint32_t kCcScratchSsa = 1u << 2;
constexpr uint32_t kCcScratchObjects = 1u << 4;
constexpr uint32_t kCcComputeDouble = 1u << 5;
constexpr uint32_t kCcResourceConstants = 1u << 6;
constexpr uint32_t kCcFcDefinedCast = 1u << 7;   // metal_cc=0x80: options.fc_defined_cast (nir_air.h)""",
        ),
        Hunk(
            "compiler_cpp_translate_options",
            "options.fc_defined_cast = (compilerSwitches() & kCcFcDefinedCast) != 0;",
            """    options.constants = constants;
    options.num_constants = numConstants;
    options.scratch_ssa = (compilerSwitches() & kCcScratchSsa) != 0;
    const char* error = nullptr;""",
            """    options.constants = constants;
    options.num_constants = numConstants;
    options.scratch_ssa = (compilerSwitches() & kCcScratchSsa) != 0;
    options.scratch_objects = (compilerSwitches() & kCcScratchObjects) != 0;
    options.resource_constants = (compilerSwitches() & kCcResourceConstants) != 0;
    options.fc_defined_cast = (compilerSwitches() & kCcFcDefinedCast) != 0;
    const char* error = nullptr;""",
        ),
        Hunk(
            "compiler_cpp_t6_helpers_and_compile_variant_head",
            "void optimizeScratchSsa(nir_shader* nir)",
            """bool compileVariant(Translation& t, PassOrder order, std::string* why) {
    ir3_compiler* compiler = theCompiler();
    nir_shader* nir = t.nir;
    if (compilerSwitches() & kCcDeadScratch) dropDeadScratch(nir);""",
            """bool usesSharedMemory(nir_shader* nir) {
    if (nir->info.shared_size != 0) return true;
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                const char* name = nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].name;
                if (strstr(name, "shared") != nullptr || strcmp(name, "barrier") == 0) return true;
            }
        }
    }
    return false;
}

void optimizeScratchSsa(nir_shader* nir) {
    bool progress;
    do {
        // copy_prop can report progress forever on AIR uber shaders; the other passes decide convergence.
        nir_copy_prop(nir);
        progress = nir_opt_constant_folding(nir);
        progress = nir_opt_algebraic(nir) || progress;
        progress = nir_opt_dead_cf(nir) || progress;
        progress = nir_opt_if(nir, nir_opt_if_optimize_phi_true_false) || progress;
        progress = nir_opt_loop(nir) || progress;
        progress = nir_opt_dce(nir) || progress;
        progress = nir_opt_peephole_select(nir, 16, true, true) || progress;
        progress = nir_opt_remove_phis(nir) || progress;
        progress = nir_opt_undef(nir) || progress;
    } while (progress);
}

bool compileVariant(Translation& t, PassOrder order, std::string* why) {
    ir3_compiler* compiler = theCompiler();
    nir_shader* nir = t.nir;
    // Capture eligibility before system-value lowering can hide subgroup operations.
    const bool computeDouble = (compilerSwitches() & kCcComputeDouble) && nir->info.stage == MESA_SHADER_COMPUTE &&
        !usesSubgroup(nir) && !usesSharedMemory(nir) && !t.info.has_threadgroup_arg;
    if (compilerSwitches() & kCcScratchObjects) optimizeScratchSsa(nir);
    if (compilerSwitches() & kCcDeadScratch) dropDeadScratch(nir);""",
        ),
        Hunk(
            "compiler_cpp_t6_wave128_compute",
            "ir3 doubled a compute stage requiring single waves",
            """    if (v->type == MESA_SHADER_FRAGMENT && !usesSubgroup(nir)) {
        v->shader_options.api_wavesize = v->shader_options.real_wavesize = IR3_SINGLE_OR_DOUBLE;
    }
    t.shader->variants = v;
    t.shader->variant_count = 1;
    if (nir->info.stage == MESA_SHADER_FRAGMENT && needsQuadHelpers(nir)) nir->info.fs.needs_quad_helper_invocations = true;
    if (ir3_compile_shader_nir(compiler, t.shader, v) != 0) return refuse(why, std::string("ir3 refused ") + t.name());""",
            """    if ((v->type == MESA_SHADER_FRAGMENT && !usesSubgroup(nir)) || computeDouble) {
        v->shader_options.api_wavesize = v->shader_options.real_wavesize = IR3_SINGLE_OR_DOUBLE;
    }
    t.shader->variants = v;
    t.shader->variant_count = 1;
    if (nir->info.stage == MESA_SHADER_FRAGMENT && needsQuadHelpers(nir)) nir->info.fs.needs_quad_helper_invocations = true;
    if (ir3_compile_shader_nir(compiler, t.shader, v) != 0) return refuse(why, std::string("ir3 refused ") + t.name());
    if ((compilerSwitches() & kCcComputeDouble) && v->type == MESA_SHADER_COMPUTE &&
        !computeDouble && v->info.double_threadsize) return refuse(why, "ir3 doubled a compute stage requiring single waves");""",
        ),
        Hunk(
            "compiler_cpp_argbuf_layout_constants",
            "bool argumentBufferLayoutConstants(const void* bitcode, size_t size, uint32_t set,\n    std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why, const FunctionConstants& supplied)",
            """bool argumentBufferLayout(const void* bitcode, size_t size, uint32_t set, std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why) {
    // under the compilers' lock as well: the front end and theCompiler() are the same ones compileAir uses, and Resident
    // Evil 4 asks for encoders on one thread while it compiles on others -- unlocked, the same function's layout came
    // back with 23 members, then 12, its set numbers garbage, and the encoders built from it wrote nothing
    std::lock_guard<std::mutex> g(gCompilerLock);
    // the interface alone: a body the front end cannot translate yet does not keep a set's layout from being known
    Translation t;
    t.mem = ralloc_context(nullptr);
    air_to_nir_options options{};
    options.interface_only = true;
    const char* error = nullptr;""",
            """bool argumentBufferLayout(const void* bitcode, size_t size, uint32_t set, std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why) {
    return argumentBufferLayoutConstants(bitcode, size, set, members, why, {});
}

bool argumentBufferLayoutConstants(const void* bitcode, size_t size, uint32_t set,
    std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why, const FunctionConstants& supplied) {
    // under the compilers' lock as well: the front end and theCompiler() are the same ones compileAir uses, and Resident
    // Evil 4 asks for encoders on one thread while it compiles on others -- unlocked, the same function's layout came
    // back with 23 members, then 12, its set numbers garbage, and the encoders built from it wrote nothing
    std::lock_guard<std::mutex> g(gCompilerLock);
    // the interface alone: a body the front end cannot translate yet does not keep a set's layout from being known
    Translation t;
    t.mem = ralloc_context(nullptr);
    air_to_nir_options options{};
    options.interface_only = true;
    air_constant_value* constants = nullptr;
    if (compilerSwitches() & kCcResourceConstants) {
        options.num_constants = air_module_function_constants(t.mem, bitcode, size, &constants);
        for (const FunctionConstant& f : supplied) {
            for (unsigned i = 0; i < options.num_constants; i++) {
                if (constants[i].index == f.index) {
                    constants[i].bits = f.bits;
                    constants[i].supplied = true;
                }
            }
        }
        options.constants = constants;
        options.resource_constants = true;
        options.fc_defined_cast = (compilerSwitches() & kCcFcDefinedCast) != 0;
    }
    const char* error = nullptr;""",
        ),
    ]


def hunks_hakios_metal_makefile() -> List[Hunk]:
    return [
        Hunk(
            "makefile_air_header_precedence",
            "F45_02_AIR_HEADER_PRECEDENCE",
            """ifneq ($(strip $(MESA)),)
MACOS_CXXFLAGS += -DHAKIOS_METAL_MESA $(HAKIOS_METAL_MACOS_MESA_CXXFLAGS)""",
            """ifneq ($(strip $(MESA)),)
# F45_02_AIR_HEADER_PRECEDENCE: prefer patched tools/mesa/air/nir_air.h over Mesa tree header
ifneq ($(wildcard ../tools/mesa/air/nir_air.h),)
MACOS_CXXFLAGS += -I$(abspath ../tools/mesa/air)
endif
MACOS_CXXFLAGS += -DHAKIOS_METAL_MESA $(HAKIOS_METAL_MACOS_MESA_CXXFLAGS)""",
        ),
    ]


# =============================================================================
# Bug #1A: userland/src/HakiosMetalCA.m (T5 1024-FC merged with F44-03)
# =============================================================================

def hunks_hakios_metal_ca() -> List[Hunk]:
    return [
        Hunk(
            "ca_fs_constants_nsdata",
            "NSData *_fsConstants;",
            """\tNSData *_fsAir;
\thakios_metal_constant _fsConstants[64];
\tunsigned _fsConstantCount;""",
            """\tNSData *_fsAir;
\tNSData *_fsConstants;
\tunsigned _fsConstantCount;""",
        ),
        Hunk(
            "ca_argbuf_encoder_constants",
            "hakios_metal_argument_buffer_layout_constants(",
            """/* An argument encoder for buffer INDEX of FUNCTION, from what the function's AIR says the set holds; nil, said, when it has
 * no set there or the front end refused it. */
static id
hm_function_argument_encoder(id function, NSUInteger index)
{
\tNSData *air = hm_bitcode_for(function, nil, NO);
\tNSString *name = [(id<MTLFunction>)function name];
\tunsigned *ids, *offsets;
\tint n;

\tn = air != nil ? hakios_metal_argument_buffer_layout([air bytes], [air length], (unsigned)index, NULL, NULL, 0) : -1;
\tif (n <= 0) {
\t\thm_print("refused: an argument encoder for buffer %lu of %s: %s; it returns nil\\n", (unsigned long)index,
\t\t\t name != nil ? [name UTF8String] : "a function", air != nil ? hakios_metal_error() : "no bitcodeData");
\t\treturn nil;
\t}
\tids = calloc((size_t)n, sizeof(unsigned));
\toffsets = calloc((size_t)n, sizeof(unsigned));
\t{
\t\tconst int filled = hakios_metal_argument_buffer_layout([air bytes], [air length], (unsigned)index, ids, offsets, (unsigned)n);""",
            """/* An argument encoder for buffer INDEX of FUNCTION, from what the function's AIR says the set holds; nil, said, when it has
 * no set there or the front end refused it. */
static unsigned hm_function_constants(id function, hakios_metal_constant *out, unsigned max);
static BOOL hm_full_function_constants(void);
static unsigned hm_full_constants(id function, id values, hakios_metal_constant *out, unsigned max, BOOL report);
static unsigned hm_constants_capacity(id function);

static id
hm_function_argument_encoder(id function, NSUInteger index)
{
\tNSData *air = hm_bitcode_for(function, nil, NO);
\tNSString *name = [(id<MTLFunction>)function name];
\tunsigned *ids, *offsets;
\tint n;
\tunsigned constantCount = 0;
\tNSMutableData *constantStorage = nil;
\tconst char *cc = getenv("HAKIOS_METAL_CC");
\tif (cc != NULL && (strtoul(cc, NULL, 0) & 0x40) != 0) {
\t\tunsigned capacity = hm_constants_capacity(function);
\t\tconstantStorage = [NSMutableData dataWithLength:capacity * sizeof(hakios_metal_constant)];
\t\thakios_metal_constant *constants = [constantStorage mutableBytes];
\t\tif (capacity != 0 && constants == NULL) return nil;
\t\tconstantCount = hm_full_function_constants() ? hm_full_constants(function, nil, constants, capacity, YES) :
\t\t\thm_function_constants(function, constants, capacity);
\t\tif (constantCount == ~0u) return nil;
\t}

\tn = air != nil ? hakios_metal_argument_buffer_layout_constants([air bytes], [air length], (unsigned)index, NULL, NULL, 0, [constantStorage bytes], constantCount) : -1;
\tif (n <= 0) {
\t\thm_print("refused: an argument encoder for buffer %lu of %s: %s; it returns nil\\n", (unsigned long)index,
\t\t\t name != nil ? [name UTF8String] : "a function", air != nil ? hakios_metal_error() : "no bitcodeData");
\t\treturn nil;
\t}
\tids = calloc((size_t)n, sizeof(unsigned));
\toffsets = calloc((size_t)n, sizeof(unsigned));
\t{
\t\tconst int filled = hakios_metal_argument_buffer_layout_constants([air bytes], [air length], (unsigned)index, ids, offsets, (unsigned)n, [constantStorage bytes], constantCount);""",
        ),
        Hunk(
            "ca_function_constants_in_full",
            "if (hm_full_function_constants()) {\n\t\tid values = function != nil",
            """static unsigned hm_function_constants(id function, hakios_metal_constant *out, unsigned max);
static unsigned hm_data_type_bytes(MTLDataType t);

/* a descriptor's function's constants: the values kept with it on the descriptor when there are some, else the function's */
static unsigned
hm_function_constants_in(id desc, void *key, id function, hakios_metal_constant *out, unsigned max)
{
\tNSArray *kept = desc != nil ? objc_getAssociatedObject(desc, key) : nil;
\tSEL valueSel = sel_getUid("constantValueWithFunctionConstant:");

\tif (function != nil && [kept count] == 2 && [kept objectAtIndex:0] == function &&""",
            """static unsigned hm_function_constants(id function, hakios_metal_constant *out, unsigned max);
static unsigned hm_data_type_bytes(MTLDataType t);
static BOOL hm_full_function_constants(void);
static unsigned hm_full_constants(id function, id values, hakios_metal_constant *out, unsigned max, BOOL report);
static unsigned hm_constants_capacity(id function);

/* a descriptor's function's constants: the values kept with it on the descriptor when there are some, else the function's */
static unsigned
hm_function_constants_in(id desc, void *key, id function, hakios_metal_constant *out, unsigned max)
{
\tNSArray *kept = desc != nil ? objc_getAssociatedObject(desc, key) : nil;
\tSEL valueSel = sel_getUid("constantValueWithFunctionConstant:");

\tif (hm_full_function_constants()) {
\t\tid values = function != nil && [kept count] == 2 && [kept objectAtIndex:0] == function ? [kept objectAtIndex:1] : nil;
\t\treturn hm_full_constants(function, values, out, max, YES);
\t}
\tif (function != nil && [kept count] == 2 && [kept objectAtIndex:0] == function &&""",
        ),
        Hunk(
            "ca_script_and_full_constants_1024",
            "struct hm_fc_diagnostic {",
            """static unsigned
hm_script_constants(const uint8_t *b, size_t size, hakios_metal_constant *out, unsigned max)
{
#define HM_FITS(o, n) ((uint64_t)(o) + (n) <= size)
\tuint32_t root, sub, vec, n, count = 0;

\tif (size < 8 || memcmp(b + 4, "AIRC", 4) != 0) {
\t\treturn 0;
\t}
\t/* field K of the table at T: its absolute position, or 0 when absent */
\tuint64_t (^field)(uint64_t, unsigned) = ^uint64_t(uint64_t t, unsigned k) {
\t\tint32_t so;
\t\tuint64_t vt;
\t\tuint16_t vlen, off;

\t\tif (!HM_FITS(t, 4)) return 0;
\t\tmemcpy(&so, b + t, 4);
\t\tvt = t - (int64_t)so;
\t\tif (!HM_FITS(vt, 4)) return 0;
\t\tmemcpy(&vlen, b + vt, 2);
\t\tif (4 + 2 * k + 2 > vlen || !HM_FITS(vt + 4 + 2 * k, 2)) return 0;
\t\tmemcpy(&off, b + vt + 4 + 2 * k, 2);
\t\treturn off != 0 ? t + off : 0;
\t};
\t/* the forward offset stored at position P, followed */
\tuint64_t (^follow)(uint64_t) = ^uint64_t(uint64_t p) {
\t\tuint32_t o;

\t\tif (p == 0 || !HM_FITS(p, 4)) return 0;
\t\tmemcpy(&o, b + p, 4);
\t\treturn HM_FITS(p + o, 1) ? p + o : 0;
\t};
\tmemcpy(&root, b, 4);
\tsub = (uint32_t)follow(field(root, 2));
\tvec = sub != 0 ? (uint32_t)follow(field(sub, 2)) : 0;
\tif (vec == 0 || !HM_FITS(vec, 4)) {
\t\tHM_ONCE("a specialization script that does not hold together (%zu bytes): its function is compiled with no constants\\n", size);
\t\treturn 0;
\t}
\tmemcpy(&n, b + vec, 4);
\tfor (uint32_t e = 0; e < n && count < max && HM_FITS(vec + 4 + 4 * e, 4); e++) {
\t\tuint64_t et = follow(vec + 4 + 4 * e), fi, ft, fv;
\t\tuint16_t index = 0;
\t\tunsigned bytes;

\t\tif (et == 0) break;
\t\tfi = field(et, 0);
\t\tft = field(et, 1);
\t\tfv = follow(field(et, 2));
\t\tif (ft == 0 || fv == 0) continue;
\t\tif (fi != 0 && HM_FITS(fi, 2)) memcpy(&index, b + fi, 2);
\t\tbytes = hm_data_type_bytes((MTLDataType)b[ft]);
\t\tif (bytes == 0 || !HM_FITS(fv, bytes)) continue;
\t\tout[count].index = index;
\t\tout[count].bits = 0;
\t\tmemcpy(&out[count].bits, b + fv, bytes);
\t\tcount++;
\t}
\treturn count;
#undef HM_FITS
}

static unsigned
hm_function_constants(id function, hakios_metal_constant *out, unsigned max)
{
\tSEL scriptSel = sel_getUid("specializationAirScript");

\tif (function != nil && [function respondsToSelector:scriptSel]) {
\t\tdispatch_data_t script = ((dispatch_data_t(*)(id, SEL))objc_msgSend)(function, scriptSel);

\t\tif (script != nil) {
\t\t\tconst void *bytes = NULL;
\t\t\tsize_t size = 0;
\t\t\tdispatch_data_t map = dispatch_data_create_map(script, &bytes, &size);
\t\t\tunsigned n = hm_script_constants(bytes, size, out, max);

\t\t\tdispatch_release(map);
\t\t\tHM_ONCE("function constants: %s was specialised by a script of %zu bytes giving %u values (the first such function)\\n",
\t\t\t\t[[function name] UTF8String], size, n);
\t\t\treturn n;
\t\t}
\t}
\treturn hm_function_constants_declared(function, out, max);
}

static unsigned
hm_function_constants_declared(id function, hakios_metal_constant *out, unsigned max)
{
\tSEL baseSel = sel_getUid("baseFunctionConstantValues"), valueSel = sel_getUid("constantValueWithFunctionConstant:");
\tNSDictionary *declared;
\tid values;
\tunsigned n = 0;

\tif (function == nil || ![function respondsToSelector:@selector(functionConstantsDictionary)] || ![function respondsToSelector:baseSel]) {
\t\treturn 0;
\t}
\tdeclared = [function functionConstantsDictionary];
\tvalues = ((id(*)(id, SEL))objc_msgSend)(function, baseSel);
\tif ([declared count] == 0 || values == nil || ![values respondsToSelector:valueSel]) {
\t\treturn 0;
\t}
\tfor (NSString *name in declared) {
\t\tMTLFunctionConstant *c = [declared objectForKey:name];
\t\tconst void *v = ((const void *(*)(id, SEL, id))objc_msgSend)(values, valueSel, c);
\t\tunsigned bytes = hm_data_type_bytes([c type]);

\t\tif (v == NULL || bytes == 0 || n >= max) {
\t\t\tcontinue;
\t\t}
\t\tout[n].index = (unsigned)[c index];
\t\tout[n].bits = 0;
\t\tmemcpy(&out[n].bits, v, bytes);
\t\tn++;
\t}
\tHM_ONCE("function constants: %s declares %lu and was given %u of them (the first function seen with constants)\\n",
\t\t[[function name] UTF8String], (unsigned long)[declared count], n);
\treturn n;
}""",
            """struct hm_fc_diagnostic {
\tunsigned supplied, dropped;
\tchar first[96];
};

static unsigned
hm_script_constants(const uint8_t *b, size_t size, hakios_metal_constant *out, unsigned max, struct hm_fc_diagnostic *diag)
{
#define HM_FITS(o, n) ((uint64_t)(o) + (n) <= size)
\tuint32_t root, sub, vec, n, count = 0;

\tif (size < 8 || memcmp(b + 4, "AIRC", 4) != 0) {
\t\tif (diag != NULL) { diag->dropped++; snprintf(diag->first, sizeof(diag->first), "invalid script header"); }
\t\treturn 0;
\t}
\t/* field K of the table at T: its absolute position, or 0 when absent */
\tuint64_t (^field)(uint64_t, unsigned) = ^uint64_t(uint64_t t, unsigned k) {
\t\tint32_t so;
\t\tuint64_t vt;
\t\tuint16_t vlen, off;

\t\tif (!HM_FITS(t, 4)) return 0;
\t\tmemcpy(&so, b + t, 4);
\t\tvt = t - (int64_t)so;
\t\tif (!HM_FITS(vt, 4)) return 0;
\t\tmemcpy(&vlen, b + vt, 2);
\t\tif (4 + 2 * k + 2 > vlen || !HM_FITS(vt + 4 + 2 * k, 2)) return 0;
\t\tmemcpy(&off, b + vt + 4 + 2 * k, 2);
\t\treturn off != 0 ? t + off : 0;
\t};
\t/* the forward offset stored at position P, followed */
\tuint64_t (^follow)(uint64_t) = ^uint64_t(uint64_t p) {
\t\tuint32_t o;

\t\tif (p == 0 || !HM_FITS(p, 4)) return 0;
\t\tmemcpy(&o, b + p, 4);
\t\treturn HM_FITS(p + o, 1) ? p + o : 0;
\t};
\tmemcpy(&root, b, 4);
\tsub = (uint32_t)follow(field(root, 2));
\tvec = sub != 0 ? (uint32_t)follow(field(sub, 2)) : 0;
\tif (vec == 0 || !HM_FITS(vec, 4)) {
\t\tif (diag != NULL) { diag->dropped++; snprintf(diag->first, sizeof(diag->first), "invalid script table"); }
\t\telse HM_ONCE("a specialization script that does not hold together (%zu bytes): its function is compiled with no constants\\n", size);
\t\treturn 0;
\t}
\tmemcpy(&n, b + vec, 4);
\tif (diag != NULL && !HM_FITS((uint64_t)vec + 4, (uint64_t)n * 4)) {
\t\tdiag->dropped++;
\t\tsnprintf(diag->first, sizeof(diag->first), "invalid script vector");
\t\treturn 0;
\t}
\tfor (uint32_t e = 0; e < n && (diag != NULL || count < max) && HM_FITS((uint64_t)vec + 4 + 4 * (uint64_t)e, 4); e++) {
\t\tuint64_t et = follow((uint64_t)vec + 4 + 4 * (uint64_t)e), fi, ft, fv;
\t\tuint16_t index = 0;
\t\tunsigned bytes;

\t\tif (et == 0) {
\t\t\tif (diag != NULL) { diag->dropped++; snprintf(diag->first, sizeof(diag->first), "invalid script entry %u", e); }
\t\t\tbreak;
\t\t}
\t\tfi = field(et, 0);
\t\tft = field(et, 1);
\t\tfv = follow(field(et, 2));
\t\tif (ft == 0 || !HM_FITS(ft, 1) || fv == 0 || (fi != 0 && !HM_FITS(fi, 2))) {
\t\t\tif (diag != NULL) { diag->dropped++; snprintf(diag->first, sizeof(diag->first), "invalid script entry %u", e); }
\t\t\tcontinue;
\t\t}
\t\tif (fi != 0 && HM_FITS(fi, 2)) memcpy(&index, b + fi, 2);
\t\tbytes = hm_data_type_bytes((MTLDataType)b[ft]);
\t\tif (diag != NULL) diag->supplied++;
\t\tif (bytes == 0 || !HM_FITS(fv, bytes) || count >= max) {
\t\t\tif (diag != NULL) {
\t\t\t\tif (diag->dropped++ == 0)
\t\t\t\t\tsnprintf(diag->first, sizeof(diag->first), "index %u (%s, type %u)", index,
\t\t\t\t\t\t bytes == 0 ? "unsupported" : count >= max ? "limit" : "invalid value", b[ft]);
\t\t\t\tif (bytes == 0) hm_print("function constants: unsupported script type %u at index %u\\n", b[ft], index);
\t\t\t}
\t\t\tcontinue;
\t\t}
\t\tout[count].index = index;
\t\tout[count].bits = 0;
\t\tmemcpy(&out[count].bits, b + fv, bytes);
\t\tcount++;
\t}
\treturn count;
#undef HM_FITS
}

static unsigned
hm_function_constants(id function, hakios_metal_constant *out, unsigned max)
{
\tSEL scriptSel = sel_getUid("specializationAirScript");

\tif (function != nil && [function respondsToSelector:scriptSel]) {
\t\tdispatch_data_t script = ((dispatch_data_t(*)(id, SEL))objc_msgSend)(function, scriptSel);

\t\tif (script != nil) {
\t\t\tconst void *bytes = NULL;
\t\t\tsize_t size = 0;
\t\t\tdispatch_data_t map = dispatch_data_create_map(script, &bytes, &size);
\t\t\tunsigned n = hm_script_constants(bytes, size, out, max, NULL);

\t\t\tdispatch_release(map);
\t\t\tHM_ONCE("function constants: %s was specialised by a script of %zu bytes giving %u values (the first such function)\\n",
\t\t\t\t[[function name] UTF8String], size, n);
\t\t\treturn n;
\t\t}
\t}
\treturn hm_function_constants_declared(function, out, max);
}

static unsigned
hm_function_constants_declared(id function, hakios_metal_constant *out, unsigned max)
{
\tSEL baseSel = sel_getUid("baseFunctionConstantValues"), valueSel = sel_getUid("constantValueWithFunctionConstant:");
\tNSDictionary *declared;
\tid values;
\tunsigned n = 0;

\tif (function == nil || ![function respondsToSelector:@selector(functionConstantsDictionary)] || ![function respondsToSelector:baseSel]) {
\t\treturn 0;
\t}
\tdeclared = [function functionConstantsDictionary];
\tvalues = ((id(*)(id, SEL))objc_msgSend)(function, baseSel);
\tif ([declared count] == 0 || values == nil || ![values respondsToSelector:valueSel]) {
\t\treturn 0;
\t}
\tfor (NSString *name in declared) {
\t\tMTLFunctionConstant *c = [declared objectForKey:name];
\t\tconst void *v = ((const void *(*)(id, SEL, id))objc_msgSend)(values, valueSel, c);
\t\tunsigned bytes = hm_data_type_bytes([c type]);

\t\tif (v == NULL || bytes == 0 || n >= max) {
\t\t\tcontinue;
\t\t}
\t\tout[n].index = (unsigned)[c index];
\t\tout[n].bits = 0;
\t\tmemcpy(&out[n].bits, v, bytes);
\t\tn++;
\t}
\tHM_ONCE("function constants: %s declares %lu and was given %u of them (the first function seen with constants)\\n",
\t\t[[function name] UTF8String], (unsigned long)[declared count], n);
\treturn n;
}

static BOOL
hm_full_function_constants(void)
{
\tconst char *cc = getenv("HAKIOS_METAL_CC");
\treturn cc != NULL && (strtoul(cc, NULL, 0) & 8) != 0;
}

static unsigned
hm_constants_capacity(id function)
{
\tif (!hm_full_function_constants()) return 64;
\tSEL scriptSel = sel_getUid("specializationAirScript");
\tif (function != nil && [function respondsToSelector:scriptSel] &&
\t    ((id(*)(id, SEL))objc_msgSend)(function, scriptSel) != nil) return 1024;
\tNSUInteger n = [function respondsToSelector:@selector(functionConstantsDictionary)] ? [[function functionConstantsDictionary] count] : 0;
\treturn (unsigned)MIN(n, (NSUInteger)1024);
}

static int
hm_constant_compare(const void *a, const void *b)
{
\tunsigned x = ((const hakios_metal_constant *)a)->index, y = ((const hakios_metal_constant *)b)->index;
\treturn x < y ? -1 : x > y ? 1 : 0;
}

static unsigned
hm_full_constants(id function, id values, hakios_metal_constant *out, unsigned max, BOOL report)
{
\tif (function == nil) return 0;
\tNSDictionary *declared = [function respondsToSelector:@selector(functionConstantsDictionary)] ? [function functionConstantsDictionary] : nil;
\tstruct hm_fc_diagnostic d = {0};
\tunsigned n = 0;
\tSEL scriptSel = sel_getUid("specializationAirScript");
\tif (values == nil && [function respondsToSelector:scriptSel]) {
\t\tdispatch_data_t script = ((dispatch_data_t(*)(id, SEL))objc_msgSend)(function, scriptSel);
\t\tif (script != nil) {
\t\t\tconst void *bytes = NULL;
\t\t\tsize_t size = 0;
\t\t\tdispatch_data_t map = dispatch_data_create_map(script, &bytes, &size);
\t\t\tn = hm_script_constants(bytes, size, out, max, &d);
\t\t\tdispatch_release(map);
\t\t\tgoto done;
\t\t}
\t}
\tSEL baseSel = sel_getUid("baseFunctionConstantValues"), valueSel = sel_getUid("constantValueWithFunctionConstant:");
\tif (values == nil && [function respondsToSelector:baseSel]) values = ((id(*)(id, SEL))objc_msgSend)(function, baseSel);
\tif (values != nil && [values respondsToSelector:valueSel]) {
\t\tNSArray *names = [[declared allKeys] sortedArrayUsingComparator:^NSComparisonResult(id a, id b) {
\t\t\tNSUInteger x = [[declared objectForKey:a] index], y = [[declared objectForKey:b] index];
\t\t\treturn x < y ? NSOrderedAscending : x > y ? NSOrderedDescending : [a compare:b];
\t\t}];
\t\tfor (NSString *name in names) {
\t\t\tMTLFunctionConstant *c = [declared objectForKey:name];
\t\t\tconst void *v = ((const void *(*)(id, SEL, id))objc_msgSend)(values, valueSel, c);
\t\t\tif (v == NULL) continue;
\t\t\td.supplied++;
\t\t\tunsigned bytes = hm_data_type_bytes([c type]);
\t\t\tif (bytes == 0 || n >= max) {
\t\t\t\tif (d.dropped++ == 0) snprintf(d.first, sizeof(d.first), "%s index %lu (%s, type %lu)",
\t\t\t\t\t[name UTF8String], (unsigned long)[c index], bytes == 0 ? "unsupported" : "limit", (unsigned long)[c type]);
\t\t\t\tif (bytes == 0 && report) hm_print("function constants: %s unsupported type %lu at index %lu (%s)\\n",
\t\t\t\t\t[[function name] UTF8String], (unsigned long)[c type], (unsigned long)[c index], [name UTF8String]);
\t\t\t\tcontinue;
\t\t\t}
\t\t\tout[n].index = (unsigned)[c index];
\t\t\tout[n].bits = 0;
\t\t\tmemcpy(&out[n].bits, v, bytes);
\t\t\tn++;
\t\t}
\t}
done:
\tif (n > 1) qsort(out, n, sizeof(*out), hm_constant_compare);
\tfor (unsigned i = 1; i < n; i++) {
\t\tif (out[i - 1].index == out[i].index) {
\t\t\tif (d.dropped++ == 0) snprintf(d.first, sizeof(d.first), "duplicate index %u", out[i].index);
\t\t\tbreak;
\t\t}
\t}
\tif (report && ([declared count] >= 1024 || d.supplied >= 1024))
\t\thm_print("function constants: %s reached the limit of 1024 entries\\n", [[function name] UTF8String]);
\tif (report) hm_print("function constants: %s supplied %u of %lu, first dropped %s%s\\n", [[function name] UTF8String],
\t\tn, (unsigned long)[declared count], d.dropped ? d.first : "none", d.dropped ? " (see above)" : "");
\treturn d.dropped ? ~0u : n;
}""",
        ),
        Hunk(
            "ca_compute_pipeline_1024_fc",
            'what:"a compute pipeline" why:@"invalid, duplicate, unsupported, or too many function constants"',
            """\t{
\t\thakios_metal_constant constants[64];
\t\tunsigned count = hm_function_constants(function, constants, 64);

\t\tuint64_t hits0 = 0, misses0 = 0, hits1 = 0, misses1 = 0;""",
            """\t{
\t\tunsigned capacity = hm_constants_capacity(function);
\t\tNSMutableData *storage = [NSMutableData dataWithLength:capacity * sizeof(hakios_metal_constant)];
\t\thakios_metal_constant *constants = [storage mutableBytes];
\t\tif (capacity != 0 && constants == NULL)
\t\t\treturn [self hakiosRefuse:error what:"a compute pipeline" why:@"cannot allocate function constants"];
\t\tunsigned count = hm_full_function_constants() ? hm_full_constants(function, nil, constants, capacity, YES) :
\t\t\thm_function_constants(function, constants, capacity);

\t\tif (count == ~0u)
\t\t\treturn [self hakiosRefuse:error what:"a compute pipeline" why:@"invalid, duplicate, unsupported, or too many function constants"];

\t\tuint64_t hits0 = 0, misses0 = 0, hits1 = 0, misses1 = 0;""",
        ),
        Hunk(
            "ca_render_pipeline_1024_fc_f44_merged",
            "F45_02_RENDER_PIPELINE_FULL_FC",
            """\tunsigned format;
\thakios_metal_constant fsSnap[64];
\tunsigned fsSnapCount = 0;

\thm_describe_function([descriptor fragmentFunction]);""",
            """\t/* F45_02_RENDER_PIPELINE_FULL_FC: dynamic NSMutableData snapshots for up to 1024 FCs */
\tunsigned format;
\tNSMutableData *vsSnap = nil;
\tunsigned vsSnapCount = 0;
\tNSMutableData *fsSnap = nil;
\tunsigned fsSnapCount = 0;

\thm_describe_function([descriptor fragmentFunction]);""",
        ),
        Hunk(
            "ca_render_pipeline_extract_1024_fc",
            'what:"a render pipeline" why:@"invalid, duplicate, unsupported, or too many function constants"',
            """\tformat = (unsigned)[[[descriptor colorAttachments] objectAtIndexedSubscript:0] pixelFormat];
\t{
\t\thakios_metal_constant vsConstants[64], fsConstants[64];
\t\tunsigned vsCount = hm_function_constants_in(descriptor, &hm_vs_key, vs, vsConstants, 64),
\t\t\t fsCount = fs != nil ? hm_function_constants_in(descriptor, &hm_fs_key, fs, fsConstants, 64) : 0;

\t\t/* (aq7) these values, once: the log line and the state's kept fragment take them, not a second read */
\t\tmemcpy(fsSnap, fsConstants, sizeof(fsSnap));
\t\tfsSnapCount = fsCount;""",
            """\tformat = (unsigned)[[[descriptor colorAttachments] objectAtIndexedSubscript:0] pixelFormat];
\t{
\t\tunsigned vsCapacity = hm_constants_capacity(vs), fsCapacity = hm_constants_capacity(fs);
\t\tNSMutableData *vsStorage = [NSMutableData dataWithLength:vsCapacity * sizeof(hakios_metal_constant)];
\t\tNSMutableData *fsStorage = [NSMutableData dataWithLength:fsCapacity * sizeof(hakios_metal_constant)];
\t\thakios_metal_constant *vsConstants = [vsStorage mutableBytes], *fsConstants = [fsStorage mutableBytes];
\t\tif ((vsCapacity != 0 && vsConstants == NULL) || (fsCapacity != 0 && fsConstants == NULL))
\t\t\treturn [self hakiosRefuse:error what:"a render pipeline" why:@"cannot allocate function constants"];
\t\tunsigned vsCount = hm_function_constants_in(descriptor, &hm_vs_key, vs, vsConstants, vsCapacity),
\t\t\t fsCount = fs != nil ? hm_function_constants_in(descriptor, &hm_fs_key, fs, fsConstants, fsCapacity) : 0;

\t\tif (vsCount == ~0u || fsCount == ~0u)
\t\t\treturn [self hakiosRefuse:error what:"a render pipeline" why:@"invalid, duplicate, unsupported, or too many function constants"];

\t\t/* (aq7) these values, once: the log line and the state's kept fragment take them, not a second read */
\t\tvsSnap = vsStorage;
\t\tvsSnapCount = vsCount;
\t\tfsSnap = fsStorage;
\t\tfsSnapCount = fsCount;""",
        ),
        Hunk(
            "ca_render_pipeline_log_and_sig_hash_1024",
            "unsigned nowCount = fn != nil ? (hm_full_function_constants()",
            """\t\thakios_metal_constant fc[64];
\t\tunsigned count = fsSnapCount;
\t\tNSMutableString *set = [NSMutableString string];

\t\tmemcpy(fc, fsSnap, sizeof(fc));
\t\t{
\t\t\t/* (aq7) did the function's own values change while this pipeline was compiled? */
\t\t\thakios_metal_constant now[64];
\t\t\tunsigned nowCount = [descriptor fragmentFunction] != nil ? hm_function_constants([descriptor fragmentFunction], now, 64) : 0;

\t\t\tif (nowCount != count || memcmp(now, fc, sizeof(now[0]) * count) != 0) {
\t\t\t\tHM_ONCE("function constants: %s's function object holds other values now than when its pipeline was "
\t\t\t\t\t"compiled (another specialisation of the same object since): the pipeline keeps its own\\n",
\t\t\t\t\t[[[descriptor fragmentFunction] name] UTF8String]);
\t\t\t}
\t\t}""",
            """\t\tconst hakios_metal_constant *fc = (const hakios_metal_constant *)[fsSnap bytes];
\t\tunsigned count = fsSnapCount;
\t\tNSMutableString *set = [NSMutableString string];
\t\t{
\t\t\t/* (aq7) did the function's own values change while this pipeline was compiled? */
\t\t\tid fn = [descriptor fragmentFunction];
\t\t\tunsigned capacity = hm_constants_capacity(fn);
\t\t\tNSMutableData *nowStorage = [NSMutableData dataWithLength:capacity * sizeof(hakios_metal_constant)];
\t\t\thakios_metal_constant *now = [nowStorage mutableBytes];
\t\t\tunsigned nowCount = fn != nil ? (hm_full_function_constants() ? hm_full_constants(fn, nil, now, capacity, NO) :
\t\t\t\thm_function_constants(fn, now, capacity)) : 0;

\t\t\tif (nowCount != count || (count != 0 && memcmp(now, fc, sizeof(now[0]) * count) != 0)) {
\t\t\t\tHM_ONCE("function constants: %s's function object holds other values now than when its pipeline was "
\t\t\t\t\t"compiled (another specialisation of the same object since): the pipeline keeps its own\\n",
\t\t\t\t\t[[[descriptor fragmentFunction] name] UTF8String]);
\t\t\t}
\t\t}""",
        ),
        Hunk(
            "ca_render_pipeline_keep_and_f44_sig_1024",
            "const hakios_metal_constant *vc = (const hakios_metal_constant *)[vsSnap bytes];\n\t\t\t\tfor (unsigned i = 0; i < vsSnapCount; i++)",
            """\t{
\t\tHakiosMetalRenderPipelineState *state = [[HakiosMetalRenderPipelineState alloc] initWithHakiosDevice:self program:program descriptor:descriptor];
\t\thakios_metal_constant fc[64];
\t\tunsigned count = fs != nil ? fsSnapCount : 0;

\t\tmemcpy(fc, fsSnap, sizeof(fc));
\t\tif (state != nil && fsAir != nil) {
\t\t\t/* F44_03_PIPELINE_SIG_HASH: deterministic signature of VS + format + samples + blend + vertexDescriptor */
\t\t\tuint64_t sig = 0xcbf29ce484222325ull;
\t\t\tconst uint8_t *vb = (const uint8_t *)[vsAir bytes];
\t\t\tconst NSUInteger vl = [vsAir length];
\t\t\tfor (NSUInteger i = 0; i < vl; i++) sig = (sig ^ vb[i]) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)vl) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)format) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)[descriptor rasterSampleCount]) * 0x100000001b3ull;
\t\t\t{
\t\t\t\thakios_metal_constant vc[64];
\t\t\t\tunsigned vcnt = hm_function_constants_in(descriptor, &hm_vs_key, vs, vc, 64);
\t\t\t\tfor (unsigned i = 0; i < vcnt; i++) {
\t\t\t\t\tsig = (sig ^ vc[i].index) * 0x100000001b3ull;
\t\t\t\t\tsig = (sig ^ vc[i].bits) * 0x100000001b3ull;
\t\t\t\t}
\t\t\t}""",
            """\t{
\t\tHakiosMetalRenderPipelineState *state = [[HakiosMetalRenderPipelineState alloc] initWithHakiosDevice:self program:program descriptor:descriptor];
\t\tconst hakios_metal_constant *fc = (const hakios_metal_constant *)[fsSnap bytes];
\t\tunsigned count = fs != nil ? fsSnapCount : 0;
\t\tif (state != nil && fsAir != nil) {
\t\t\t/* F44_03_PIPELINE_SIG_HASH: deterministic signature of VS + format + samples + blend + vertexDescriptor */
\t\t\tuint64_t sig = 0xcbf29ce484222325ull;
\t\t\tconst uint8_t *vb = (const uint8_t *)[vsAir bytes];
\t\t\tconst NSUInteger vl = [vsAir length];
\t\t\tfor (NSUInteger i = 0; i < vl; i++) sig = (sig ^ vb[i]) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)vl) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)format) * 0x100000001b3ull;
\t\t\tsig = (sig ^ (uint64_t)[descriptor rasterSampleCount]) * 0x100000001b3ull;
\t\t\t{
\t\t\t\tconst hakios_metal_constant *vc = (const hakios_metal_constant *)[vsSnap bytes];
\t\t\t\tfor (unsigned i = 0; i < vsSnapCount; i++) {
\t\t\t\t\tsig = (sig ^ vc[i].index) * 0x100000001b3ull;
\t\t\t\t\tsig = (sig ^ vc[i].bits) * 0x100000001b3ull;
\t\t\t\t}
\t\t\t}""",
        ),
        Hunk(
            "ca_dealloc_release_fs_constants",
            "[_fsConstants release];",
            """\t[_specialised release];
\t[_fsAir release];
\tif (_program != NULL) {""",
            """\t[_specialised release];
\t[_fsAir release];
\t[_fsConstants release];
\tif (_program != NULL) {""",
        ),
        Hunk(
            "ca_keep_fragment_nsdata",
            "_fsConstants = count != 0 ? [[NSData alloc] initWithBytes:constants length:count * sizeof(*constants)] : nil;",
            """\t_fsConstantCount = count < 64 ? count : 64;
\tmemcpy(_fsConstants, constants, _fsConstantCount * sizeof(*constants));""",
            """\t_fsConstantCount = count;
\t_fsConstants = count != 0 ? [[NSData alloc] initWithBytes:constants length:count * sizeof(*constants)] : nil;""",
        ),
        Hunk(
            "ca_program_for_global_key_and_spec_nsdata",
            "[_fsConstants bytes], _fsConstantCount,",
            """\tglobalKey = hm_f44_spec_cache_key(_specPipelineHash, _fsAirHash, [_fsAir length], _fsConstants, _fsConstantCount,
\t\t\t\t\t  (unsigned)_specBinding, (const uint8_t *)[key bytes], [key length]);""",
            """\tglobalKey = hm_f44_spec_cache_key(_specPipelineHash, _fsAirHash, [_fsAir length],
\t\t\t\t\t  (const hakios_metal_constant *)[_fsConstants bytes], _fsConstantCount,
\t\t\t\t\t  (unsigned)_specBinding, (const uint8_t *)[key bytes], [key length]);""",
        ),
        Hunk(
            "ca_program_for_specialize_call_nsdata",
            "hakios_metal_program_specialize(_program, [_fsAir bytes], [_fsAir length],\n\t\t\t\t\t\t\t\t\t\t\t (const hakios_metal_constant *)[_fsConstants bytes], _fsConstantCount,",
            """\t\t\t\thakios_metal_program *p = hakios_metal_program_specialize(_program, [_fsAir bytes], [_fsAir length], _fsConstants, _fsConstantCount,
\t\t\t\t\t\t\t\t\t\t\t (unsigned)_specBinding, [key bytes], [key length]);""",
            """\t\t\t\thakios_metal_program *p = hakios_metal_program_specialize(_program, [_fsAir bytes], [_fsAir length],
\t\t\t\t\t\t\t\t\t\t\t (const hakios_metal_constant *)[_fsConstants bytes], _fsConstantCount,
\t\t\t\t\t\t\t\t\t\t\t (unsigned)_specBinding, [key bytes], [key length]);""",
        ),
    ]


# =============================================================================
# Bug #1B + #2A: vayu_wifi_up_mac13.c (Dock dir + native System.keychain init)
# =============================================================================

def hunks_wifi_up_mac13() -> List[Hunk]:
    return [
        Hunk(
            "wifi_up_user_dock_dir",
            "F45_02_USER_DOCK_DIR",
            """\t\tstatic const char *const rels[] = {
\t\t\t"Library",
\t\t\t"Library/Preferences",
\t\t\t"Library/Preferences/ByHost",
\t\t\t"Library/Caches",
\t\t\t"Library/Mobile Documents",
\t\t};""",
            """\t\t/* F45_02_USER_DOCK_DIR: create Application Support/Dock so desktoppicture.db can open cleanly */
\t\tstatic const char *const rels[] = {
\t\t\t"Library",
\t\t\t"Library/Application Support",
\t\t\t"Library/Application Support/Dock",
\t\t\t"Library/Preferences",
\t\t\t"Library/Preferences/ByHost",
\t\t\t"Library/Caches",
\t\t\t"Library/Mobile Documents",
\t\t};""",
        ),
        Hunk(
            "wifi_up_sysdir_keychains",
            "F45_02_SYSDIR_KEYCHAINS",
            """\t\t{ "/private/var/db/LaunchServices",              0755,  false },
\t\t{ "/Library/Preferences",                        0755,  false },""",
            """\t\t{ "/private/var/db/LaunchServices",              0755,  false },
\t\t/* F45_02_SYSDIR_KEYCHAINS: ensure native System.keychain & SystemKey parent dirs exist */
\t\t{ "/private/var/db",                             0755,  false },
\t\t{ "/Library/Keychains",                          0755,  false },
\t\t{ "/Library/Preferences",                        0755,  false },""",
        ),
        Hunk(
            "wifi_up_native_syskc_helper",
            "F45_02_NATIVE_SYSKC_INIT",
            """static void
read_kernel_bootargs(vayu_mac13_bootargs_t *out)
{
\tchar raw[4096];
\tsize_t len = sizeof(raw) - 1U;

\tmemset(raw, 0, sizeof(raw));
\tif (sysctlbyname("kern.bootargs", raw, &len, NULL, 0) == 0) {
\t\traw[len < sizeof(raw) ? len : sizeof(raw) - 1U] = '\\0';
\t\tvayu_mac13_parse_bootargs(raw, out);
\t} else {
\t\tmemset(out, 0, sizeof(*out));
\t}
}""",
            """/* F45_02_NATIVE_SYSKC_INIT: opt-in native /Library/Keychains/System.keychain bootstrap
 * gated on boot-arg macos_syskc_init=1 (default 0). Prevents SecurityAgent "Keychain 'System'
 * cannot be found to store 'Identity Root.'" modal popup by running Apple's native
 * /usr/sbin/systemkeychain -C -f once when System.keychain is missing or empty. */
static bool
bootarg_flag_u32(const char *raw, const char *key, uint32_t *val_out)
{
\tsize_t klen = strlen(key);
\tconst char *p = raw;
\tbool found = false;

\tif (raw == NULL || klen == 0U) {
\t\treturn false;
\t}
\twhile (*p != '\\0') {
\t\twhile (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;
\t\tif (*p == '\\0') break;
\t\tconst char *s = p;
\t\twhile (*p != '\\0' && *p != ' ' && *p != '\\t' && *p != '\\n' && *p != '\\r') p++;
\t\tsize_t n = (size_t)(p - s);
\t\tif (n > klen + 1U && memcmp(s, key, klen) == 0 && s[klen] == '=') {
\t\t\tchar *endp = NULL;
\t\t\tunsigned long v = strtoul(s + klen + 1U, &endp, 0);
\t\t\tif (endp == s + n) {
\t\t\t\tif (val_out != NULL) *val_out = (uint32_t)v;
\t\t\t\tfound = true;
\t\t\t}
\t\t}
\t}
\treturn found;
}

static void
ensure_native_system_keychain(const char *root_prefix, bool syskc_enabled)
{
\tchar kc_path[512];
\tstruct stat st;
\tconst char *pfx = (root_prefix != NULL) ? root_prefix : "";

\tif (!syskc_enabled) {
\t\treturn;
\t}
\tif (snprintf(kc_path, sizeof(kc_path), "%s/Library/Keychains/System.keychain", pfx) >= (int)sizeof(kc_path)) {
\t\treturn;
\t}
\tif (stat(kc_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
\t\tprintf("vayu-wifi-up: native System.keychain already present (%lld bytes)\\n",
\t\t    (long long)st.st_size);
\t\treturn;
\t}
\tif (pfx[0] != '\\0') {
\t\tprintf("vayu-wifi-up: [prefix=%s] would run /usr/sbin/systemkeychain -C -f\\n", pfx);
\t\treturn;
\t}
\tchar *const skc_args[] = {
\t\t(char *)"systemkeychain", (char *)"-C", (char *)"-f", NULL
\t};
\tint rc = run_tool_bounded("/usr/sbin/systemkeychain", skc_args, 15);
\tprintf("vayu-wifi-up: native systemkeychain -C -f rc=%d\\n", rc);
}

static bool g_syskc_init_bootarg = false;

static void
read_kernel_bootargs(vayu_mac13_bootargs_t *out)
{
\tchar raw[4096];
\tsize_t len = sizeof(raw) - 1U;
\tuint32_t syskc_val = 0U;

\tmemset(raw, 0, sizeof(raw));
\tif (sysctlbyname("kern.bootargs", raw, &len, NULL, 0) == 0) {
\t\traw[len < sizeof(raw) ? len : sizeof(raw) - 1U] = '\\0';
\t\tvayu_mac13_parse_bootargs(raw, out);
\t\tg_syskc_init_bootarg = bootarg_flag_u32(raw, "macos_syskc_init", &syskc_val) && (syskc_val != 0U);
\t} else {
\t\tmemset(out, 0, sizeof(*out));
\t\tg_syskc_init_bootarg = false;
\t}
}""",
        ),
        Hunk(
            "wifi_up_main_invoke_syskc",
            "F45_02_MAIN_SYSKC_CALL",
            """\t/* Step 1: Always ensure cache + cfprefsd + Finder directories exist */
\tensure_system_dirs(root_prefix, users_root);
\tif (dirs_only) {
\t\treturn 0;
\t}

\t/* Step 2: Check opt-in gate (macos_wifi_native=1) */
\tread_kernel_bootargs(&ba);""",
            """\t/* Step 1: Always ensure cache + cfprefsd + Finder + Keychains + Dock directories exist */
\tensure_system_dirs(root_prefix, users_root);

\t/* Step 2: Read kernel boot-args (always check opt-in macos_syskc_init=1 even if wifi_native=0) */
\tread_kernel_bootargs(&ba);
\t/* F45_02_MAIN_SYSKC_CALL */
\tensure_native_system_keychain(root_prefix, g_syskc_init_bootarg);
\tif (dirs_only) {
\t\treturn 0;
\t}""",
        ),
    ]


# =============================================================================
# Bug #3: iokit/Kernel/vayu.bt.dt.cpp (thread_call + IODataQueue + fixed mode 3)
# =============================================================================

def hunks_vayu_bt_dt() -> List[Hunk]:
    return [
        Hunk(
            "bt_dt_includes_f45",
            "F45_02_BT_HB_INCLUDES",
            """/* F44_04_BT_HB_INCLUDES: opt-in vayu_bt_hb_fix=1 timer & Mach notify headers */
#include <IOKit/IOLocks.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/OSMessageNotification.h>
#include <kern/ipc_mig.h>
#include <mach/message.h>""",
            """/* F45_02_BT_HB_INCLUDES: opt-in vayu_bt_hb_fix=N thread_call + IODataQueue + Mach notify headers */
#include <IOKit/IODataQueueShared.h>
#include <IOKit/IOLocks.h>
#include <IOKit/OSMessageNotification.h>
#include <kern/clock.h>
#include <kern/ipc_mig.h>
#include <kern/thread_call.h>
#include <mach/message.h>""",
        ),
        Hunk(
            "bt_dt_config_f45",
            "F45_02_BT_HB_CONFIG",
            """#define VAYU_BT_NOTIFY_TYPE_BLUT        0x426c7554u
#define VAYU_BT_HB_PERIOD_DEFAULT_MS    30000u
#define VAYU_BT_HB_PERIOD_MIN_MS        1000u
#define VAYU_BT_HB_PERIOD_MAX_MS        60000u
#define VAYU_BT_HB_MAX_CONSEC_ERRS      8u

static uint32_t
vayu_bt_hb_fix_mode(void)
{
\tstatic bool checked = false;
\tstatic uint32_t mode = 0u;

\tif (!checked) {
\t\tuint32_t v = 0u;
\t\tif (PE_parse_boot_argn("vayu_bt_hb_fix", &v, sizeof(v))) {
\t\t\tmode = v;
\t\t}
\t\tchecked = true;
\t}
\treturn mode;
}

static uint32_t
vayu_bt_hb_period_ms(void)
{
\tstatic bool checked = false;
\tstatic uint32_t ms = VAYU_BT_HB_PERIOD_DEFAULT_MS;

\tif (!checked) {
\t\tuint32_t v = 0u;
\t\tif (PE_parse_boot_argn("vayu_bt_hb_ms", &v, sizeof(v)) && v != 0u) {
\t\t\tms = v < VAYU_BT_HB_PERIOD_MIN_MS ? VAYU_BT_HB_PERIOD_MIN_MS :
\t\t\t     v > VAYU_BT_HB_PERIOD_MAX_MS ? VAYU_BT_HB_PERIOD_MAX_MS : v;
\t\t}
\t\tchecked = true;
\t}
\treturn ms;
}""",
            """/* F45_02_BT_HB_CONFIG:
 *   vayu_bt_hb_fix=0 (default): disabled (legacy behavior)
 *   vayu_bt_hb_fix=1 (recommended): bare 24-byte IODataQueue notification (msgh_id=0) + IODataQueueMemory init
 *   vayu_bt_hb_fix=2: bare 24-byte Mach notification with msgh_id='BluT'
 *   vayu_bt_hb_fix=3: fixed OSNotificationHeader64 (msgh_id=53, type=160, reference[1]=0, reference[2]=refCon)
 *   vayu_bt_hb_fix=4: enqueue 4-byte heartbeat entry into 0xfe IODataQueue ring + bare msgh_id=0 notify
 *   vayu_bt_hb_init_ms: first heartbeat delay (default 1000 ms, clamped 100..15000 ms)
 *   vayu_bt_hb_ms:      steady-state period (default 10000 ms, clamped 1000..30000 ms) */
#define VAYU_BT_NOTIFY_TYPE_BLUT        0x426c7554u
#define VAYU_BT_SHMEM_TYPE_FE           0xfeu
#define VAYU_BT_SHMEM_TYPE_FF           0xffu
#define VAYU_BT_SHMEM_SIZE              65536u
#define VAYU_BT_HB_INIT_DEFAULT_MS      1000u
#define VAYU_BT_HB_INIT_MIN_MS          100u
#define VAYU_BT_HB_INIT_MAX_MS          15000u
#define VAYU_BT_HB_PERIOD_DEFAULT_MS    10000u
#define VAYU_BT_HB_PERIOD_MIN_MS        1000u
#define VAYU_BT_HB_PERIOD_MAX_MS        30000u
#define VAYU_BT_HB_MAX_CONSEC_ERRS      8u

static uint32_t
vayu_bt_hb_fix_mode(void)
{
\tstatic bool checked = false;
\tstatic uint32_t mode = 0u;

\tif (!checked) {
\t\tuint32_t v = 0u;
\t\tif (PE_parse_boot_argn("vayu_bt_hb_fix", &v, sizeof(v))) {
\t\t\tmode = v;
\t\t}
\t\tchecked = true;
\t}
\treturn mode;
}

static uint32_t
vayu_bt_hb_init_ms(void)
{
\tstatic bool checked = false;
\tstatic uint32_t ms = VAYU_BT_HB_INIT_DEFAULT_MS;

\tif (!checked) {
\t\tuint32_t v = 0u;
\t\tif (PE_parse_boot_argn("vayu_bt_hb_init_ms", &v, sizeof(v)) && v != 0u) {
\t\t\tms = v < VAYU_BT_HB_INIT_MIN_MS ? VAYU_BT_HB_INIT_MIN_MS :
\t\t\t     v > VAYU_BT_HB_INIT_MAX_MS ? VAYU_BT_HB_INIT_MAX_MS : v;
\t\t}
\t\tchecked = true;
\t}
\treturn ms;
}

static uint32_t
vayu_bt_hb_period_ms(void)
{
\tstatic bool checked = false;
\tstatic uint32_t ms = VAYU_BT_HB_PERIOD_DEFAULT_MS;

\tif (!checked) {
\t\tuint32_t v = 0u;
\t\tif (PE_parse_boot_argn("vayu_bt_hb_ms", &v, sizeof(v)) && v != 0u) {
\t\t\tms = v < VAYU_BT_HB_PERIOD_MIN_MS ? VAYU_BT_HB_PERIOD_MIN_MS :
\t\t\t     v > VAYU_BT_HB_PERIOD_MAX_MS ? VAYU_BT_HB_PERIOD_MAX_MS : v;
\t\t}
\t\tchecked = true;
\t}
\treturn ms;
}""",
        ),
        Hunk(
            "bt_dt_members_f45",
            "F45_02_BT_HB_MEMBERS",
            """\t/* F44_04_BT_HB_MEMBERS: lock order is ALWAYS fHeartbeatWL gate -> fNotifyLock */
\tIOLock *                   fNotifyLock;
\tIOWorkLoop *               fHeartbeatWL;
\tIOTimerEventSource *       fHeartbeatTimer;
\tbool                       fHeartbeatClosing;
\tuint32_t                   fHeartbeatSent;
\tuint32_t                   fHeartbeatConsecErrs;

\tIOReturn method(uint32_t selector, IOExternalMethodArguments * args);
\tIOReturn unknown(uint32_t selector, IOExternalMethodArguments * args);
\tIOReturn answer(IOExternalMethodArguments * args, const uint8_t * bytes, uint32_t length,
\t    uint64_t * out);
\tvoid teardownHeartbeat(void);
\tvoid sendHeartbeatTick(IOTimerEventSource * sender);
\tstatic void heartbeatTimerAction(OSObject * owner, IOTimerEventSource * sender);""",
            """\t/* F45_02_BT_HB_MEMBERS: thread_call_t + generation counter + fNotifyLock (zero WL race/UAF) */
\tIOLock *                   fNotifyLock;
\tthread_call_t              fHeartbeatCall;
\tuint32_t                   fHeartbeatGen;
\tpid_t                      fClientPid;
\tbool                       fHeartbeatClosing;
\tuint32_t                   fHeartbeatSent;
\tuint32_t                   fHeartbeatConsecErrs;

\tIOReturn method(uint32_t selector, IOExternalMethodArguments * args);
\tIOReturn unknown(uint32_t selector, IOExternalMethodArguments * args);
\tIOReturn answer(IOExternalMethodArguments * args, const uint8_t * bytes, uint32_t length,
\t    uint64_t * out);
\tvoid teardownHeartbeat(void);
\tvoid armHeartbeatLocked(uint32_t delay_ms);
\tbool enqueueHeartbeatDataQueueLocked(uint32_t seq);
\tvoid sendHeartbeatTick(uint32_t gen);
\tstatic void heartbeatCallout(thread_call_param_t param0, thread_call_param_t param1);""",
        ),
        Hunk(
            "bt_dt_lifecycle_f45",
            "F45_02_BT_HB_LIFECYCLE",
            """\t/* F44_04_BT_HB_INIT */
\tfNotifyLock = IOLockAlloc();
\tfHeartbeatWL = NULL;
\tfHeartbeatTimer = NULL;
\tfHeartbeatClosing = false;
\tfHeartbeatSent = 0;
\tfHeartbeatConsecErrs = 0;
\treturn true;
}

bool
IOBluetoothHCIUserClient::start(IOService * provider)
{
\tfOwner = OSDynamicCast(IOBluetoothHCIController, provider);
\tif (fOwner == NULL || !IOUserClient::start(provider)) {
\t\treturn false;
\t}
\t/*
\t * The properties the framework reads before it sends anything are refreshed here, on this
\t * client's own thread, and the three reads that need the controller itself (its features, its
\t * name, its scan state) go through the bridge once. Each of them says no at once when the
\t * transport is not up or a POSIX client has it, so an open before step 9 changes nothing.
\t */
\tif (vayu_bt_bridge_user_client()) {
\t\tfOwner->publishPowerState();
\t\tfOwner->readControllerInfo();
\t}
\t/* F44_04_BT_HB_START: create bounded 30s heartbeat timer only when vayu_bt_hb_fix != 0 */
\tif (vayu_bt_hb_fix_mode() != 0u && fNotifyLock != NULL) {
\t\tIOWorkLoop * wl = IOWorkLoop::workLoop();
\t\tIOTimerEventSource * timer = NULL;
\t\tif (wl != NULL) {
\t\t\ttimer = IOTimerEventSource::timerEventSource(this,
\t\t\t    &IOBluetoothHCIUserClient::heartbeatTimerAction);
\t\t\tif (timer != NULL && wl->addEventSource(timer) == kIOReturnSuccess) {
\t\t\t\tIOLockLock(fNotifyLock);
\t\t\t\tfHeartbeatWL = wl;
\t\t\t\tfHeartbeatTimer = timer;
\t\t\t\tIOLockUnlock(fNotifyLock);
\t\t\t\twl = NULL;
\t\t\t\ttimer = NULL;
\t\t\t}
\t\t}
\t\tOSSafeReleaseNULL(timer);
\t\tOSSafeReleaseNULL(wl);
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] opened type %u: IOBluetoothHCIUserClient is up "
\t    "(controller power %u, transport %s, hb_fix %u)\\n", fName, proc_selfpid(), (unsigned)fType,
\t    (unsigned)fOwner->controllerPowerState(),
\t    vayu_bt_bridge_transport_up() ? "up" : "not up", (unsigned)vayu_bt_hb_fix_mode());
\treturn true;
}

/* F44_04_BT_HB_LIFECYCLE: idempotent teardown + bounded non-blocking Mach heartbeat */
void
IOBluetoothHCIUserClient::teardownHeartbeat(void)
{
\tIOTimerEventSource * timer = NULL;
\tIOWorkLoop * wl = NULL;

\tif (fNotifyLock != NULL) {
\t\tIOLockLock(fNotifyLock);
\t\tfHeartbeatClosing = true;
\t\ttimer = fHeartbeatTimer;
\t\tfHeartbeatTimer = NULL;
\t\twl = fHeartbeatWL;
\t\tfHeartbeatWL = NULL;
\t\tIOLockUnlock(fNotifyLock);
\t} else {
\t\tfHeartbeatClosing = true;
\t\ttimer = fHeartbeatTimer;
\t\tfHeartbeatTimer = NULL;
\t\twl = fHeartbeatWL;
\t\tfHeartbeatWL = NULL;
\t}
\tif (timer != NULL) {
\t\ttimer->cancelTimeout();
\t\tif (wl != NULL) {
\t\t\twl->removeEventSource(timer);
\t\t}
\t\ttimer->release();
\t}
\tif (wl != NULL) {
\t\twl->release();
\t}
}

void
IOBluetoothHCIUserClient::heartbeatTimerAction(OSObject * owner, IOTimerEventSource * sender)
{
\tIOBluetoothHCIUserClient * self = OSDynamicCast(IOBluetoothHCIUserClient, owner);

\tif (self != NULL) {
\t\tself->sendHeartbeatTick(sender);
\t}
}

void
IOBluetoothHCIUserClient::sendHeartbeatTick(IOTimerEventSource * sender)
{
\tuint32_t mode = vayu_bt_hb_fix_mode();
\tbool rearm = false;
\tmach_msg_return_t kr = MACH_MSG_SUCCESS;
\tbool log_first = false;
\tbool log_err = false;
\tuint32_t sent_snap = 0;

\tif (mode == 0u || fNotifyLock == NULL) {
\t\treturn;
\t}
\tIOLockLock(fNotifyLock);
\tif (!fHeartbeatClosing && !isInactive()) {
\t\tmach_port_t port = NULL;
\t\tio_user_reference_t refCon = 0;
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == VAYU_BT_NOTIFY_TYPE_BLUT &&
\t\t\t    fNotifyPorts[i] != NULL) {
\t\t\t\tport = fNotifyPorts[i];
\t\t\t\trefCon = fNotifyRefCon[i];
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t\tif (port != NULL) {
\t\t\tif (mode == 3u) {
\t\t\t\tstruct {
\t\t\t\t\tmach_msg_header_t      hdr;
\t\t\t\t\tOSNotificationHeader64 notify;
\t\t\t\t} msg;
\t\t\t\tbzero(&msg, sizeof(msg));
\t\t\t\tmsg.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
\t\t\t\tmsg.hdr.msgh_size = sizeof(msg);
\t\t\t\tmsg.hdr.msgh_remote_port = port;
\t\t\t\tmsg.hdr.msgh_local_port = MACH_PORT_NULL;
\t\t\t\tmsg.hdr.msgh_id = kOSNotificationMessageID;
\t\t\t\tmsg.notify.size = 0;
\t\t\t\tmsg.notify.type = VAYU_BT_NOTIFY_TYPE_BLUT;
\t\t\t\tmsg.notify.reference[1] = refCon;
\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg.hdr, msg.hdr.msgh_size,
\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);
\t\t\t} else {
\t\t\t\tmach_msg_header_t msg;
\t\t\t\tbzero(&msg, sizeof(msg));
\t\t\t\tmsg.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
\t\t\t\tmsg.msgh_size = sizeof(msg);
\t\t\t\tmsg.msgh_remote_port = port;
\t\t\t\tmsg.msgh_local_port = MACH_PORT_NULL;
\t\t\t\tmsg.msgh_id = (mode == 2u) ? (mach_msg_id_t)VAYU_BT_NOTIFY_TYPE_BLUT : 0;
\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg, msg.msgh_size,
\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);
\t\t\t}
\t\t\tif (kr == MACH_MSG_SUCCESS || kr == MACH_SEND_TIMED_OUT) {
\t\t\t\tfHeartbeatSent++;
\t\t\t\tfHeartbeatConsecErrs = 0;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_first = (fHeartbeatSent == 1);
\t\t\t\trearm = !fHeartbeatClosing;
\t\t\t} else if (kr == MACH_SEND_INVALID_DEST) {
\t\t\t\tfHeartbeatConsecErrs++;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_err = true;
\t\t\t\trearm = false;
\t\t\t} else {
\t\t\t\tfHeartbeatConsecErrs++;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_err = (fHeartbeatConsecErrs == 1 || fHeartbeatConsecErrs >= VAYU_BT_HB_MAX_CONSEC_ERRS);
\t\t\t\trearm = !fHeartbeatClosing && (fHeartbeatConsecErrs < VAYU_BT_HB_MAX_CONSEC_ERRS);
\t\t\t}
\t\t}
\t}
\tIOLockUnlock(fNotifyLock);
\tif (log_first) {
\t\tbtucLog("IOBluetoothHCIController: %s 'BluT' heartbeat #1 sent (mode %u, period %u ms, kr %#x)\\n",
\t\t    fName, (unsigned)mode, (unsigned)vayu_bt_hb_period_ms(), (unsigned)kr);
\t} else if (log_err) {
\t\tbtucLog("IOBluetoothHCIController: %s 'BluT' heartbeat send kr=%#x (sent %u, rearm %u)\\n",
\t\t    fName, (unsigned)kr, (unsigned)sent_snap, rearm ? 1u : 0u);
\t}
\tif (rearm && sender != NULL) {
\t\tsender->setTimeoutMS(vayu_bt_hb_period_ms());
\t}
}""",
            """\t/* F45_02_BT_HB_INIT */
\tfNotifyLock = IOLockAlloc();
\tfHeartbeatCall = NULL;
\tfHeartbeatGen = 0;
\tfClientPid = proc_selfpid();
\tfHeartbeatClosing = false;
\tfHeartbeatSent = 0;
\tfHeartbeatConsecErrs = 0;
\treturn true;
}

bool
IOBluetoothHCIUserClient::start(IOService * provider)
{
\tfOwner = OSDynamicCast(IOBluetoothHCIController, provider);
\tif (fOwner == NULL || !IOUserClient::start(provider)) {
\t\treturn false;
\t}
\t/*
\t * The properties the framework reads before it sends anything are refreshed here, on this
\t * client's own thread, and the three reads that need the controller itself (its features, its
\t * name, its scan state) go through the bridge once. Each of them says no at once when the
\t * transport is not up or a POSIX client has it, so an open before step 9 changes nothing.
\t */
\tif (vayu_bt_bridge_user_client()) {
\t\tfOwner->publishPowerState();
\t\tfOwner->readControllerInfo();
\t}
\t/* F45_02_BT_HB_START: allocate race-free thread_call_t when vayu_bt_hb_fix != 0 */
\tif (vayu_bt_hb_fix_mode() != 0u && fNotifyLock != NULL) {
\t\tthread_call_t call = thread_call_allocate_with_options(
\t\t    &IOBluetoothHCIUserClient::heartbeatCallout, (thread_call_param_t)this,
\t\t    THREAD_CALL_PRIORITY_KERNEL_HIGH, THREAD_CALL_OPTIONS_ONCE);
\t\tif (call != NULL) {
\t\t\tIOLockLock(fNotifyLock);
\t\t\tfHeartbeatCall = call;
\t\t\tIOLockUnlock(fNotifyLock);
\t\t}
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] opened type %u: IOBluetoothHCIUserClient is up "
\t    "(controller power %u, transport %s, hb_fix %u, init %u ms, period %u ms)\\n",
\t    fName, (int)fClientPid, (unsigned)fType,
\t    (unsigned)fOwner->controllerPowerState(),
\t    vayu_bt_bridge_transport_up() ? "up" : "not up",
\t    (unsigned)vayu_bt_hb_fix_mode(), (unsigned)vayu_bt_hb_init_ms(),
\t    (unsigned)vayu_bt_hb_period_ms());
\treturn true;
}

/* F45_02_BT_HB_LIFECYCLE: synchronous thread_call_cancel_wait teardown + bounded Mach/IODataQueue heartbeat */
void
IOBluetoothHCIUserClient::teardownHeartbeat(void)
{
\tthread_call_t call = NULL;

\tif (fNotifyLock != NULL) {
\t\tIOLockLock(fNotifyLock);
\t\tfHeartbeatClosing = true;
\t\tfHeartbeatGen++;
\t\tcall = fHeartbeatCall;
\t\tfHeartbeatCall = NULL;
\t\tIOLockUnlock(fNotifyLock);
\t} else {
\t\tfHeartbeatClosing = true;
\t\tfHeartbeatGen++;
\t\tcall = fHeartbeatCall;
\t\tfHeartbeatCall = NULL;
\t}
\tif (call != NULL) {
\t\tthread_call_cancel_wait(call);
\t\tthread_call_free(call);
\t}
}

void
IOBluetoothHCIUserClient::armHeartbeatLocked(uint32_t delay_ms)
{
\tif (fHeartbeatClosing || fHeartbeatCall == NULL) {
\t\treturn;
\t}
\tuint64_t deadline = 0;
\tclock_interval_to_deadline(delay_ms, kMillisecondScale, &deadline);
\tthread_call_enter1_delayed(fHeartbeatCall,
\t    (thread_call_param_t)(uintptr_t)fHeartbeatGen, deadline);
}

bool
IOBluetoothHCIUserClient::enqueueHeartbeatDataQueueLocked(uint32_t seq)
{
\tIOBufferMemoryDescriptor * md = NULL;
\tfor (unsigned i = 0; i < 4; i++) {
\t\tif (fShmemUsed[i] && fShmemTypes[i] == VAYU_BT_SHMEM_TYPE_FE && fShmem[i] != NULL) {
\t\t\tmd = fShmem[i];
\t\t\tbreak;
\t\t}
\t}
\tif (md == NULL) {
\t\treturn false;
\t}
\tuint8_t * raw = (uint8_t *)md->getBytesNoCopy();
\tif (raw == NULL) {
\t\treturn false;
\t}
\tIODataQueueMemory * dq = (IODataQueueMemory *)raw;
\tconst uint32_t max_q = VAYU_BT_SHMEM_SIZE - (uint32_t)DATA_QUEUE_MEMORY_HEADER_SIZE -
\t    (uint32_t)DATA_QUEUE_MEMORY_APPENDIX_SIZE;
\tconst uint32_t qsize = dq->queueSize;
\tconst uint32_t head = os_atomic_load(&dq->head, acquire);
\tconst uint32_t tail = dq->tail;
\tconst uint32_t data_size = sizeof(uint32_t);
\tconst uint32_t entry_size = (uint32_t)DATA_QUEUE_ENTRY_HEADER_SIZE + data_size;
\tif (qsize == 0u || qsize > max_q || head > qsize || tail > qsize || entry_size >= qsize) {
\t\treturn false;
\t}
\tuint8_t * base = raw + DATA_QUEUE_MEMORY_HEADER_SIZE;
\tif (tail >= head) {
\t\tif (qsize - tail >= entry_size) {
\t\t\tuint32_t new_tail = tail + entry_size;
\t\t\tif (new_tail == qsize && head == 0u) {
\t\t\t\treturn false;
\t\t\t}
\t\t\tmemcpy(base + tail, &data_size, sizeof(data_size));
\t\t\tmemcpy(base + tail + DATA_QUEUE_ENTRY_HEADER_SIZE, &seq, sizeof(seq));
\t\t\tos_atomic_store(&dq->tail, new_tail, release);
\t\t\treturn true;
\t\t}
\t\tif (head <= entry_size) {
\t\t\treturn false;
\t\t}
\t\tuint32_t zero_sz = 0u;
\t\tmemcpy(base + tail, &zero_sz, sizeof(zero_sz));
\t\tmemcpy(base, &data_size, sizeof(data_size));
\t\tmemcpy(base + DATA_QUEUE_ENTRY_HEADER_SIZE, &seq, sizeof(seq));
\t\tos_atomic_store(&dq->tail, entry_size, release);
\t\treturn true;
\t}
\tif (head - tail <= entry_size) {
\t\treturn false;
\t}
\tmemcpy(base + tail, &data_size, sizeof(data_size));
\tmemcpy(base + tail + DATA_QUEUE_ENTRY_HEADER_SIZE, &seq, sizeof(seq));
\tos_atomic_store(&dq->tail, tail + entry_size, release);
\treturn true;
}

void
IOBluetoothHCIUserClient::heartbeatCallout(thread_call_param_t param0, thread_call_param_t param1)
{
\tIOBluetoothHCIUserClient * self = (IOBluetoothHCIUserClient *)param0;

\tif (self != NULL) {
\t\tself->sendHeartbeatTick((uint32_t)(uintptr_t)param1);
\t}
}

void
IOBluetoothHCIUserClient::sendHeartbeatTick(uint32_t gen)
{
\tuint32_t mode = vayu_bt_hb_fix_mode();
\tbool rearm = false;
\tmach_msg_return_t kr = MACH_MSG_SUCCESS;
\tbool log_tick = false;
\tbool log_err = false;
\tbool dq_pushed = false;
\tuint32_t sent_snap = 0;

\tif (mode == 0u || fNotifyLock == NULL) {
\t\treturn;
\t}
\tIOLockLock(fNotifyLock);
\tif (!fHeartbeatClosing && !isInactive() && fHeartbeatCall != NULL && gen == fHeartbeatGen) {
\t\tmach_port_t port = NULL;
\t\tio_user_reference_t refCon = 0;
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == VAYU_BT_NOTIFY_TYPE_BLUT &&
\t\t\t    fNotifyPorts[i] != NULL) {
\t\t\t\tport = fNotifyPorts[i];
\t\t\t\trefCon = fNotifyRefCon[i];
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t\tif (port != NULL) {
\t\t\tif (mode == 3u) {
\t\t\t\tstruct {
\t\t\t\t\tmach_msg_header_t      hdr;
\t\t\t\t\tOSNotificationHeader64 notify;
\t\t\t\t} msg;
\t\t\t\tbzero(&msg, sizeof(msg));
\t\t\t\tmsg.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
\t\t\t\tmsg.hdr.msgh_size = sizeof(msg);
\t\t\t\tmsg.hdr.msgh_remote_port = port;
\t\t\t\tmsg.hdr.msgh_local_port = MACH_PORT_NULL;
\t\t\t\tmsg.hdr.msgh_id = kOSNotificationMessageID;
\t\t\t\tmsg.notify.size = 0;
\t\t\t\tmsg.notify.type = kIOServiceMessageNotificationType;
\t\t\t\tmsg.notify.reference[kIOAsyncCalloutFuncIndex] = 0;
\t\t\t\tmsg.notify.reference[kIOAsyncCalloutRefconIndex] = refCon;
\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg.hdr, msg.hdr.msgh_size,
\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);
\t\t\t} else {
\t\t\t\tif (mode == 4u) {
\t\t\t\t\tdq_pushed = enqueueHeartbeatDataQueueLocked(fHeartbeatSent + 1u);
\t\t\t\t}
\t\t\t\tmach_msg_header_t msg;
\t\t\t\tbzero(&msg, sizeof(msg));
\t\t\t\tmsg.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
\t\t\t\tmsg.msgh_size = sizeof(msg);
\t\t\t\tmsg.msgh_remote_port = port;
\t\t\t\tmsg.msgh_local_port = MACH_PORT_NULL;
\t\t\t\tmsg.msgh_id = (mode == 2u) ? (mach_msg_id_t)VAYU_BT_NOTIFY_TYPE_BLUT : 0;
\t\t\t\tkr = mach_msg_send_from_kernel_with_options(&msg, msg.msgh_size,
\t\t\t\t    MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);
\t\t\t}
\t\t\tif (kr == MACH_MSG_SUCCESS || kr == MACH_SEND_TIMED_OUT) {
\t\t\t\tfHeartbeatSent++;
\t\t\t\tfHeartbeatConsecErrs = 0;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_tick = (fHeartbeatSent <= 4u) || ((fHeartbeatSent % 16u) == 0u);
\t\t\t\trearm = !fHeartbeatClosing;
\t\t\t} else if (kr == MACH_SEND_INVALID_DEST) {
\t\t\t\tfHeartbeatConsecErrs++;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_err = true;
\t\t\t\trearm = false;
\t\t\t} else {
\t\t\t\tfHeartbeatConsecErrs++;
\t\t\t\tsent_snap = fHeartbeatSent;
\t\t\t\tlog_err = (fHeartbeatConsecErrs == 1 || fHeartbeatConsecErrs >= VAYU_BT_HB_MAX_CONSEC_ERRS);
\t\t\t\trearm = !fHeartbeatClosing && (fHeartbeatConsecErrs < VAYU_BT_HB_MAX_CONSEC_ERRS);
\t\t\t}
\t\t\tif (rearm && !fHeartbeatClosing && fHeartbeatCall != NULL && gen == fHeartbeatGen) {
\t\t\t\tarmHeartbeatLocked(vayu_bt_hb_period_ms());
\t\t\t}
\t\t}
\t}
\tIOLockUnlock(fNotifyLock);
\tif (log_tick) {
\t\tbtucLog("IOBluetoothHCIController: %s[%d] 'BluT' heartbeat #%u sent (mode %u, period %u ms, dq %u, kr %#x)\\n",
\t\t    fName, (int)fClientPid, (unsigned)sent_snap, (unsigned)mode,
\t\t    (unsigned)vayu_bt_hb_period_ms(), dq_pushed ? 1u : 0u, (unsigned)kr);
\t} else if (log_err) {
\t\tbtucLog("IOBluetoothHCIController: %s[%d] 'BluT' heartbeat send kr=%#x (sent %u, rearm %u)\\n",
\t\t    fName, (int)fClientPid, (unsigned)kr, (unsigned)sent_snap, rearm ? 1u : 0u);
\t}
}""",
        ),
        Hunk(
            "bt_dt_regport_and_shmem_f45",
            "F45_02_BT_HB_REGPORT_AND_SHMEM",
            """IOReturn
IOBluetoothHCIUserClient::registerNotificationPort(mach_port_t port, UInt32 type,
    io_user_reference_t refCon)
{
\tmach_port_t old = NULL;
\tIOTimerEventSource * timer = NULL;
\tbool arm_hb = false, cancel_hb = false;
\tunsigned slot = 4;

\t/* F44_04_BT_HB_REGPORT: lock-protected slot update; retain timer before unlock to keep WL->lock order */
\tif (fNotifyLock != NULL) {
\t\tIOLockLock(fNotifyLock);
\t}
\tfor (unsigned i = 0; i < 4; i++) {
\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == type) {
\t\t\tslot = i;
\t\t\tbreak;
\t\t}
\t}
\tif (slot == 4) {
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (!fNotifyUsed[i]) {
\t\t\t\tslot = i;
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
\tif (slot == 4) {
\t\tslot = 3;
\t}
\told = fNotifyPorts[slot];
\tfNotifyUsed[slot] = (port != NULL);
\tfNotifyTypes[slot] = type;
\tfNotifyPorts[slot] = port;
\tfNotifyRefCon[slot] = refCon;
\tif (vayu_bt_hb_fix_mode() != 0u && type == VAYU_BT_NOTIFY_TYPE_BLUT &&
\t    !fHeartbeatClosing && fHeartbeatTimer != NULL) {
\t\tfHeartbeatConsecErrs = 0;
\t\ttimer = fHeartbeatTimer;
\t\ttimer->retain();
\t\tarm_hb = (port != NULL);
\t\tcancel_hb = (port == NULL);
\t}
\tif (fNotifyLock != NULL) {
\t\tIOLockUnlock(fNotifyLock);
\t}
\tif (old != NULL) {
\t\treleaseNotificationPort(old);
\t}
\tif (timer != NULL) {
\t\tif (arm_hb) {
\t\t\ttimer->setTimeoutMS(vayu_bt_hb_period_ms());
\t\t} else if (cancel_hb) {
\t\t\ttimer->cancelTimeout();
\t\t}
\t\ttimer->release();
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] notification port for type %#x slot %u (reference %#llx%s)\\n",
\t    fName, proc_selfpid(), (unsigned)type, slot, (unsigned long long)refCon,
\t    arm_hb ? ", hb armed" : "");
\treturn kIOReturnSuccess;
}

IOReturn
IOBluetoothHCIUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options,
    IOMemoryDescriptor ** memory)
{
\tunsigned slot = 4;
\tIOBufferMemoryDescriptor * md;

\tif (memory == NULL) {
\t\treturn kIOReturnBadArgument;
\t}
\tfor (unsigned i = 0; i < 4; i++) {
\t\tif (fShmemUsed[i] && fShmemTypes[i] == type) {
\t\t\tslot = i;
\t\t\tbreak;
\t\t}
\t}
\tif (slot == 4) {
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (!fShmemUsed[i]) {
\t\t\t\tslot = i;
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
\tif (slot == 4) {
\t\treturn kIOReturnNoResources;
\t}
\tif (fShmem[slot] == NULL) {
\t\t/* 64 KB zero-initialized shared page for macOS bluetoothd IODataQueue / shared state */
\t\tmd = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
\t\t    kIODirectionInOut | kIOMemoryKernelUserShared, 65536, PAGE_SIZE);
\t\tif (md == NULL) {
\t\t\treturn kIOReturnNoMemory;
\t\t}
\t\tbzero(md->getBytesNoCopy(), 65536);
\t\tfShmem[slot] = md;
\t\tfShmemTypes[slot] = type;
\t\tfShmemUsed[slot] = true;
\t}
\tfShmem[slot]->retain();
\t*memory = fShmem[slot];
\tif (options != NULL) {
\t\t*options = 0;
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] clientMemoryForType %#x slot %u (65536 B)\\n",
\t    fName, proc_selfpid(), (unsigned)type, slot);
\treturn kIOReturnSuccess;
}""",
            """/* F45_02_BT_HB_REGPORT_AND_SHMEM */
IOReturn
IOBluetoothHCIUserClient::registerNotificationPort(mach_port_t port, UInt32 type,
    io_user_reference_t refCon)
{
\tmach_port_t old = NULL;
\tbool arm_hb = false;
\tunsigned slot = 4;

\tif (fNotifyLock != NULL) {
\t\tIOLockLock(fNotifyLock);
\t}
\tfor (unsigned i = 0; i < 4; i++) {
\t\tif (fNotifyUsed[i] && fNotifyTypes[i] == type) {
\t\t\tslot = i;
\t\t\tbreak;
\t\t}
\t}
\tif (slot == 4) {
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (!fNotifyUsed[i]) {
\t\t\t\tslot = i;
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
\tif (slot == 4) {
\t\tslot = 3;
\t}
\told = fNotifyPorts[slot];
\tfNotifyUsed[slot] = (port != NULL);
\tfNotifyTypes[slot] = type;
\tfNotifyPorts[slot] = port;
\tfNotifyRefCon[slot] = refCon;
\tif (vayu_bt_hb_fix_mode() != 0u && type == VAYU_BT_NOTIFY_TYPE_BLUT &&
\t    !fHeartbeatClosing && fHeartbeatCall != NULL) {
\t\tfHeartbeatConsecErrs = 0;
\t\tfHeartbeatGen++;
\t\tif (port != NULL) {
\t\t\tarmHeartbeatLocked(vayu_bt_hb_init_ms());
\t\t\tarm_hb = true;
\t\t} else {
\t\t\tthread_call_cancel(fHeartbeatCall);
\t\t}
\t}
\tif (fNotifyLock != NULL) {
\t\tIOLockUnlock(fNotifyLock);
\t}
\tif (old != NULL) {
\t\treleaseNotificationPort(old);
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] notification port for type %#x slot %u (reference %#llx%s)\\n",
\t    fName, (int)fClientPid, (unsigned)type, slot, (unsigned long long)refCon,
\t    arm_hb ? ", hb armed" : "");
\treturn kIOReturnSuccess;
}

IOReturn
IOBluetoothHCIUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options,
    IOMemoryDescriptor ** memory)
{
\tunsigned slot = 4;
\tIOBufferMemoryDescriptor * md;
\tbool dq_inited = false;

\tif (memory == NULL) {
\t\treturn kIOReturnBadArgument;
\t}
\tif (fNotifyLock != NULL) {
\t\tIOLockLock(fNotifyLock);
\t}
\tfor (unsigned i = 0; i < 4; i++) {
\t\tif (fShmemUsed[i] && fShmemTypes[i] == type) {
\t\t\tslot = i;
\t\t\tbreak;
\t\t}
\t}
\tif (slot == 4) {
\t\tfor (unsigned i = 0; i < 4; i++) {
\t\t\tif (!fShmemUsed[i]) {
\t\t\t\tslot = i;
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
\tif (slot == 4) {
\t\tif (fNotifyLock != NULL) {
\t\t\tIOLockUnlock(fNotifyLock);
\t\t}
\t\treturn kIOReturnNoResources;
\t}
\tif (fShmem[slot] == NULL) {
\t\t/* 64 KB shared page for macOS bluetoothd IODataQueue / shared state */
\t\tmd = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
\t\t    kIODirectionInOut | kIOMemoryKernelUserShared, VAYU_BT_SHMEM_SIZE, PAGE_SIZE);
\t\tif (md == NULL) {
\t\t\tif (fNotifyLock != NULL) {
\t\t\t\tIOLockUnlock(fNotifyLock);
\t\t\t}
\t\t\treturn kIOReturnNoMemory;
\t\t}
\t\tbzero(md->getBytesNoCopy(), VAYU_BT_SHMEM_SIZE);
\t\tif (vayu_bt_hb_fix_mode() != 0u &&
\t\t    (type == VAYU_BT_SHMEM_TYPE_FE || type == VAYU_BT_SHMEM_TYPE_FF)) {
\t\t\tIODataQueueMemory * dq = (IODataQueueMemory *)md->getBytesNoCopy();
\t\t\tdq->queueSize = VAYU_BT_SHMEM_SIZE - (uint32_t)DATA_QUEUE_MEMORY_HEADER_SIZE -
\t\t\t    (uint32_t)DATA_QUEUE_MEMORY_APPENDIX_SIZE;
\t\t\tdq->head = 0;
\t\t\tdq->tail = 0;
\t\t\tdq_inited = true;
\t\t}
\t\tfShmem[slot] = md;
\t\tfShmemTypes[slot] = type;
\t\tfShmemUsed[slot] = true;
\t}
\tfShmem[slot]->retain();
\t*memory = fShmem[slot];
\tif (fNotifyLock != NULL) {
\t\tIOLockUnlock(fNotifyLock);
\t}
\tif (options != NULL) {
\t\t*options = 0;
\t}
\tbtucLog("IOBluetoothHCIController: %s[%d] clientMemoryForType %#x slot %u (%u B%s)\\n",
\t    fName, (int)fClientPid, (unsigned)type, slot, (unsigned)VAYU_BT_SHMEM_SIZE,
\t    dq_inited ? ", IODataQueue init" : "");
\treturn kIOReturnSuccess;
}""",
        ),
    ]


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply Task F45-02 macOS 13.4 Aqua Desktop polish patches")
    ap.add_argument("--ul-root", type=Path, help="Path to f10-mac-ul userland tree")
    ap.add_argument("--wifi-up", type=Path, help="Path to vayu_wifi_up_mac13.c")
    ap.add_argument("--bt-dt", type=Path, help="Path to iokit/Kernel/vayu.bt.dt.cpp")
    ap.add_argument("--check", action="store_true", help="Dry-run: verify anchors without modifying files")
    ap.add_argument("--allow-symlinks", action="store_true",
                    help="Allow patching through symlinked subdirs (e.g. symlinked tools/)")
    args = ap.parse_args()

    if not args.ul_root and not args.wifi_up and not args.bt_dt:
        ap.error("Specify at least one of --ul-root, --wifi-up, or --bt-dt")

    if args.ul_root and not args.check and not args.allow_symlinks:
        tools_dir = args.ul_root / "tools"
        if tools_dir.is_symlink():
            print(
                f"[ERROR] {tools_dir} is a symlink to {tools_dir.resolve()}; "
                "copy tools/mesa/air as a real directory first (or pass --allow-symlinks).",
                file=sys.stderr,
            )
            return 3

    jobs: List[Tuple[Path, List[Hunk], bool]] = []
    if args.ul_root:
        ul = args.ul_root
        jobs.extend([
            (ul / "tools/mesa/air/air_intrinsics.c", hunks_air_intrinsics(), True),
            (ul / "tools/mesa/air/air_private.h", hunks_air_private(), True),
            (ul / "tools/mesa/air/nir_air.h", hunks_nir_air(), True),
            (ul / "tools/mesa/air/air_to_nir.c", hunks_air_to_nir(), True),
            (ul / "hakios-metal/include/hakios-metal/compiler.hpp", hunks_compiler_hpp(), True),
            (ul / "hakios-metal/include/hakios-metal/hakios_metal.h", hunks_hakios_metal_h(), True),
            (ul / "hakios-metal/src/c_api.cpp", hunks_c_api_cpp(), True),
            (ul / "hakios-metal/src/compiler.cpp", hunks_compiler_cpp(), True),
            (ul / "hakios-metal/Makefile", hunks_hakios_metal_makefile(), False),
            (ul / "userland/src/HakiosMetalCA.m", hunks_hakios_metal_ca(), True),
        ])
    if args.wifi_up:
        jobs.append((args.wifi_up, hunks_wifi_up_mac13(), True))
    if args.bt_dt:
        jobs.append((args.bt_dt, hunks_vayu_bt_dt(), True))

    total_pending = 0
    total_already = 0
    mode_tag = "CHECK" if args.check else "APPLY"
    for path, hunks, do_brace in jobs:
        if not path.is_file():
            print(f"[ERROR] missing target file: {path}", file=sys.stderr)
            return 2
        pending, already = apply_hunks(path, hunks, args.check, brace_check=do_brace)
        total_pending += pending
        total_already += already
        print(
            f"[{mode_tag}] {path}: {pending} {'pending' if args.check else 'applied'}, "
            f"{already} already present ({len(hunks)} total)"
        )

    print(
        f"[SUMMARY] mode={mode_tag} files={len(jobs)} "
        f"{'pending' if args.check else 'applied'}={total_pending} already={total_already}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
