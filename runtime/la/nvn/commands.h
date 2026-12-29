// What the game's drawing commands become: a list of records, kept until the game uses that command memory again.
// All numbers in them are in our own byte order.
// The commands and what their arguments mean were learned from ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include "nvn.h"
#include <stdbool.h>

enum {
    CMD_SYNC, CMD_EVENT, CMD_COUNTER, CMD_REPORT_VALUE, CMD_CALL,      // these matter to the game itself, drawing or not
    CMD_PROGRAM,            // ProgramRef
    CMD_BLEND, CMD_CHANNEL_MASK, CMD_COLOR, CMD_DEPTH_STENCIL, CMD_MULTISAMPLE, CMD_POLYGON,  // the state object's bytes
    CMD_VERTEX_ATTRIBS,     // count, VertexAttribState[]
    CMD_VERTEX_STREAMS,     // count, VertexStreamState[]
    CMD_VERTEX_BUFFERS,     // first, count, BufferRange[]
    CMD_UNIFORM_BUFFERS,    // stage, first, count, BufferRange[]
    CMD_STORAGE_BUFFERS,    // the same
    CMD_TEXTURES,           // stage, first, count, handles
    CMD_TEXTURE_POOL, CMD_SAMPLER_POOL,                                // the pool object's address
    CMD_RENDER_TARGETS,     // RenderTargets (only `count` colors)
    CMD_VIEWPORT,           // 4 floats: x, y, width, height
    CMD_SCISSOR,            // 4 numbers
    CMD_DEPTH_RANGE,        // 2 floats
    CMD_VALUE,              // sub: VALUE_*
    CMD_CLEAR_COLOR,        // index, channel mask, 4 floats
    CMD_CLEAR_DEPTH_STENCIL,// depth (float), depth too?, stencil, stencil mask
    CMD_CLEAR_TEXTURE,      // ImageRef, 4 floats, channel mask
    CMD_CLEAR_BUFFER,       // address, size, value
    CMD_DRAW,               // DrawCall
    CMD_DISPATCH,           // 3 group counts
    CMD_COPY_BUFFER,        // from, to, size
    CMD_BUFFER_TO_TEXTURE,  // address, ImageRef
    CMD_TEXTURE_TO_BUFFER,  // address, ImageRef
    CMD_COPY_TEXTURE,       // ImageRef from, ImageRef to, flags
    CMD_UPDATE_BUFFER,      // address, size, bytes
};
enum { VALUE_BLEND_COLOR, VALUE_STENCIL_REF, VALUE_STENCIL_MASK, VALUE_STENCIL_VALUE_MASK, VALUE_PRIMITIVE_RESTART,
       VALUE_POLYGON_OFFSET, VALUE_ALPHA_REF, VALUE_ROW_STRIDE, VALUE_IMAGE_STRIDE };

typedef struct { uint8_t op, sub; uint16_t words; uint32_t d[]; } Cmd;  // words: the whole record, 4 bytes each
typedef struct { uint32_t address, size; } BufferRange;
typedef struct { uint32_t stages, code[2], control[2], pad; uint64_t hash[2]; } ProgramRef;     // vertex + pixel, or compute in [0]
typedef struct { uint32_t texture; TextureView view; } PictureRef;       // the game's NVNtexture, and a view if view.set
typedef struct { PictureRef p; int32_t at[3], size[3]; } ImageRef;       // size 0: up to the edge
typedef struct { uint32_t count; PictureRef depth, color[8]; } RenderTargets;
typedef struct { uint32_t mode, index_type, first, count, indices, base_vertex, base_instance, instances; } DrawCall; // index_type 3: none

extern int nvn_drawing;                     // ZLAU_DRAW=1: record everything and draw it
void nvn_run_list(void *list);              // carry out a list, on the thread that calls
void draw_frame_end(void);
void draw_command(const Cmd *r);            // one record that isn't for the game itself (draw_wiiu.c)
uint32_t gpu_execute(void *list);           // nvn_run_list on the drawing thread, later: which job that is
uint32_t gpu_lined_up(void);                // how many jobs there have been
void gpu_wait(uint32_t job);                // for the GPU to be done with it, or one frame less for the thread that shows them
void gpu_wait_job(uint32_t job);            // the same, always to the end
void gpu_finish(void);                      // with everything
bool gpu_done(uint32_t job);
bool gpu_numbers(void);                     // has the list being carried out written numbers (gpu_later)?
bool gpu_now(uint32_t from, uint32_t size); // those in this memory: write them now, something in the same list reads them
void gpu_later(uint32_t address, uint32_t value, bool add);     // write a number once the GPU has got there
void gpu_present(const Window *w, uint32_t texture);
void gpu_texels_written(uint32_t texture);  // the CPU changed a texture's pixels
void gpu_pool_gone(uint32_t from, uint32_t size);   // a memory pool is about to go
uint64_t shader_hash(uint32_t code, uint32_t control);
