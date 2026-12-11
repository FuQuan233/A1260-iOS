#!/usr/bin/env python3
"""
Generate type-safe C dispatch thunks mapping iOS 6.1.3 OpenGLES.framework
GLIFunctionDispatch (all 344 slots from gli_dispatch_offsets.h) into Mesa 23.3.6
struct _glapi_table (glapitable.h).
"""

import re
from collections import defaultdict

GLI_H = "/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260/outputs/A1260-iOS/gpu/gli_dispatch_offsets.h"
GLAPI_H = "/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260/work/a1260-mesa-build/build-ios/src/mapi/glapi/gen/glapitable.h"
OUT_C = "/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260/outputs/A1260-iOS/gpu/gli_mesa_thunks_gen.c"

# Parse GLI_SLOT_*
slot_to_names = defaultdict(list)
for m in re.finditer(r"#define\s+GLI_SLOT_(gl\w+)\s+(\d+)", open(GLI_H).read()):
    slot_to_names[int(m.group(2))].append(m.group(1))

# Parse struct _glapi_table fields
glapi_fields = {}
for m in re.finditer(
    r"^\s*([A-Za-z0-9_*\s]+?)\s*\(GLAPIENTRYP\s+(\w+)\)\s*\(([^)]*)\);",
    open(GLAPI_H).read(),
    re.M,
):
    ret = re.sub(r"\s+", " ", m.group(1)).strip()
    name = m.group(2).strip()
    args = re.sub(r"\s+", " ", m.group(3)).strip()
    glapi_fields[name] = (ret, args)

# Explicit aliases where iOS name differs from Mesa _glapi_table field name
EXPLICIT_MAP = {
    "MultiTexCoord4f": "MultiTexCoord4fARB",
    "MultiTexCoord4x": "MultiTexCoord4x",
    "VertexAttrib1f": "VertexAttrib1fARB",
    "VertexAttrib2f": "VertexAttrib2fARB",
    "VertexAttrib3f": "VertexAttrib3fARB",
    "VertexAttrib4f": "VertexAttrib4fARB",
    "VertexAttrib1fv": "VertexAttrib1fvARB",
    "VertexAttrib2fv": "VertexAttrib2fvARB",
    "VertexAttrib3fv": "VertexAttrib3fvARB",
    "VertexAttrib4fv": "VertexAttrib4fvARB",
    "PointSizePointerOES": "PointSizePointerOES",
    "MapBufferOES": "MapBuffer",
    "UnmapBufferOES": "UnmapBuffer",
    "GetBufferPointervOES": "GetBufferPointerv",
    "MapBufferRangeEXT": "MapBufferRange",
    "FlushMappedBufferRangeEXT": "FlushMappedBufferRange",
    "BindVertexArrayOES": "BindVertexArray",
    "DeleteVertexArraysOES": "DeleteVertexArrays",
    "GenVertexArraysOES": "GenVertexArrays",
    "IsVertexArrayOES": "IsVertexArray",
    "TexStorage2DEXT": "TexStorage2D",
    "DiscardFramebufferEXT": "DiscardFramebufferEXT",
    "FenceSyncAPPLE": "FenceSync",
    "IsSyncAPPLE": "IsSync",
    "DeleteSyncAPPLE": "DeleteSync",
    "ClientWaitSyncAPPLE": "ClientWaitSync",
    "WaitSyncAPPLE": "WaitSync",
    "GetInteger64vAPPLE": "GetInteger64v",
    "GetSyncivAPPLE": "GetSynciv",
    "RenderbufferStorageMultisampleAPPLE": "RenderbufferStorageMultisample",
    "LabelObjectEXT": "ObjectLabel",
    "GetObjectLabelEXT": "GetObjectLabel",
    "GenQueriesEXT": "GenQueries",
    "DeleteQueriesEXT": "DeleteQueries",
    "IsQueryEXT": "IsQuery",
    "BeginQueryEXT": "BeginQuery",
    "EndQueryEXT": "EndQuery",
    "GetQueryivEXT": "GetQueryiv",
    "GetQueryObjectivEXT": "GetQueryObjectiv",
    "GetQueryObjectuivEXT": "GetQueryObjectuiv",
    "ProgramParameteriEXT": "ProgramParameteri",
    "UseProgramStagesEXT": "UseProgramStages",
    "ActiveShaderProgramEXT": "ActiveShaderProgram",
    "CreateShaderProgramvEXT": "CreateShaderProgramv",
    "BindProgramPipelineEXT": "BindProgramPipeline",
    "DeleteProgramPipelinesEXT": "DeleteProgramPipelines",
    "GenProgramPipelinesEXT": "GenProgramPipelines",
    "IsProgramPipelineEXT": "IsProgramPipeline",
    "GetProgramPipelineivEXT": "GetProgramPipelineiv",
    "ValidateProgramPipelineEXT": "ValidateProgramPipeline",
    "GetProgramPipelineInfoLogEXT": "GetProgramPipelineInfoLog",
    "ProgramUniform1iEXT": "ProgramUniform1i",
    "ProgramUniform2iEXT": "ProgramUniform2i",
    "ProgramUniform3iEXT": "ProgramUniform3i",
    "ProgramUniform4iEXT": "ProgramUniform4i",
    "ProgramUniform1fEXT": "ProgramUniform1f",
    "ProgramUniform2fEXT": "ProgramUniform2f",
    "ProgramUniform3fEXT": "ProgramUniform3f",
    "ProgramUniform4fEXT": "ProgramUniform4f",
    "ProgramUniform1ivEXT": "ProgramUniform1iv",
    "ProgramUniform2ivEXT": "ProgramUniform2iv",
    "ProgramUniform3ivEXT": "ProgramUniform3iv",
    "ProgramUniform4ivEXT": "ProgramUniform4iv",
    "ProgramUniform1fvEXT": "ProgramUniform1fv",
    "ProgramUniform2fvEXT": "ProgramUniform2fv",
    "ProgramUniform3fvEXT": "ProgramUniform3fv",
    "ProgramUniform4fvEXT": "ProgramUniform4fv",
    "ProgramUniformMatrix2fvEXT": "ProgramUniformMatrix2fv",
    "ProgramUniformMatrix3fvEXT": "ProgramUniformMatrix3fv",
    "ProgramUniformMatrix4fvEXT": "ProgramUniformMatrix4fv",
}

# Slots handled by custom hand-written wrappers in mesa_eagl_bridge.c
CUSTOM_SLOTS = {
    5,    # glBindTexture (sync with GLEngine + Mesa)
    10,   # glClear (mark FBO dirty)
    59,   # glDeleteTextures (sync with GLEngine + Mesa + cleanup IOSurface)
    65,   # glDrawArrays (mark FBO dirty)
    67,   # glDrawElements (mark FBO dirty)
    89,   # glFinish (flush + sync IOSurface render target)
    90,   # glFlush (flush + sync IOSurface render target)
    98,   # glGenTextures (sync with GLEngine + Mesa)
    117,  # glGetString (augment extensions for iOS compatibility)
    195,  # glPixelStorei (handle Apple GL_UNPACK_ROW_BYTES_APPLE 0x8A16!)
    251,  # glScissor (track scissor rect for diagnostics)
    301,  # glTexImage2D (normalize Apple BGRA/8888_REV + row_bytes)
    307,  # glTexSubImage2D (normalize Apple BGRA/8888_REV + row_bytes)
    342,  # glActiveTexture (track per-unit bound_tex2d for IOSurface seed refresh)
    591,  # glDeleteProgram / glDeleteShader (shared slot on Apple!)
    595,  # glShaderSource (capture source on error)
    596,  # glCompileShader (log compile failures)
    599,  # glLinkProgram (log link failures)
    666,  # glBindRenderbuffer (sync with GLEngine + Mesa)
    667,  # glDeleteRenderbuffers (sync with GLEngine + Mesa)
    668,  # glGenRenderbuffers (sync with GLEngine + Mesa)
    669,  # glRenderbufferStorage (sync with GLEngine + Mesa)
    672,  # glBindFramebuffer (track active FBO)
    677,  # glFramebufferTexture2D (track IOSurface texture color attachment!)
    679,  # glFramebufferRenderbuffer (track IOSurface rbo color attachment)
    901,  # glDiscardFramebufferEXT (sync dirty IOSurfaces)
    905,  # glFenceSyncAPPLE (flush + sync dirty IOSurfaces — used by QuartzCore!)
    908,  # glClientWaitSyncAPPLE (sync dirty IOSurfaces)
    909,  # glWaitSyncAPPLE (sync dirty IOSurfaces)
}

def resolve_mesa_field(glname):
    base = glname[2:]
    if base in EXPLICIT_MAP and EXPLICIT_MAP[base] in glapi_fields:
        return EXPLICIT_MAP[base]
    if base in glapi_fields:
        return base
    for suf in ("OES", "EXT", "APPLE", "ARB"):
        if base.endswith(suf):
            stem = base[:-len(suf)]
            for cand in (stem, stem + "EXT", stem + "ARB", stem + "OES"):
                if cand in glapi_fields:
                    return cand
    return None

def parse_arg_names(args_str):
    if args_str == "void" or not args_str:
        return [], ""
    parts = [p.strip() for p in args_str.split(",")]
    names = []
    norm_decls = []
    for idx, p in enumerate(parts):
        # Extract parameter name (last identifier, stripping array brackets if any)
        m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*(\[\s*\d*\s*\])?$", p)
        if m and m.group(1) not in ("void", "char", "int", "float", "double", "short", "long", "unsigned", "signed", "const"):
            nm = m.group(1)
            names.append(nm)
            norm_decls.append(p)
        else:
            nm = f"a{idx}"
            names.append(nm)
            norm_decls.append(f"{p} {nm}")
    return names, ", ".join(norm_decls)

lines = []
lines.append("/* Auto-generated by gen_gli_thunks.py — DO NOT EDIT BY HAND */")
lines.append("/* Maps iOS 6.1.3 OpenGLES.framework GLIFunctionDispatch -> Mesa _glapi_table */")
lines.append("")

install_entries = []
unmatched = []
shared_info = []

for slot in sorted(slot_to_names.keys()):
    names = slot_to_names[slot]
    if len(names) > 1:
        shared_info.append((slot, names))
    if slot in CUSTOM_SLOTS:
        continue
    primary = names[0]
    field = resolve_mesa_field(primary)
    if not field:
        unmatched.append((slot, names))
        continue
    ret, args = glapi_fields[field]
    arg_names, decl_args = parse_arg_names(args)
    c_params = "void *gli_ctx" + (f", {decl_args}" if decl_args else "")
    call_args = ", ".join(arg_names)
    fn_name = f"gli_thunk_{slot}_{primary}"
    lines.append(f"static {ret} {fn_name}({c_params})")
    lines.append("{")
    lines.append("    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);")
    if ret == "void":
        lines.append(f"    if (tbl && tbl->{field}) tbl->{field}({call_args});")
    else:
        lines.append(f"    return (tbl && tbl->{field}) ? tbl->{field}({call_args}) : ({ret})0;")
    lines.append("}")
    lines.append("")
    install_entries.append((slot, fn_name, primary, field))

lines.append("static void mali_install_generated_thunks(void **disp)")
lines.append("{")
for slot, fn_name, primary, field in install_entries:
    lines.append(f"    disp[{slot}] = (void *){fn_name}; /* {primary} -> {field} */")
lines.append("}")
lines.append("")

open(OUT_C, "w").write("\n".join(lines))
print(f"Generated {len(install_entries)} thunks + {len(CUSTOM_SLOTS)} custom slots -> {OUT_C}")
print(f"Shared slots ({len(shared_info)}):")
for s, ns in shared_info:
    print(f"  slot {s:3d}: {ns}")
print(f"Unmatched slots ({len(unmatched)}):")
for s, ns in unmatched:
    print(f"  slot {s:3d}: {ns}")
