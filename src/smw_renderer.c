/* Host renderer. Mode-1 tile decoding/composition follows the sibling
 * Super Metroid custom renderer; level addressing and object ownership are SMW.
 * Per-line immutable snapshots retain IRQ/HDMA changes without replaying logic. */
#include "smw_renderer.h"
#include "raster_snapshot.h"
#include "snes/mode7_hd.h"
#include "snes/ppu_brightness.h"
#include "common_rtl.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
/* 1: this renderer draws every mode 1 line, also at the native width, on
 * several cores, and the PPU leaves out those pixels. */
#ifndef SMW_RENDER_PARALLEL
#define SMW_RENDER_PARALLEL 0
#endif
#if SMW_RENDER_PARALLEL
#include "render_workers.h"
#include <pthread.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
/* With the caller. The game and its sound keep two cores busy. */
#ifndef SMW_RENDER_THREADS
#define SMW_RENDER_THREADS 2
#endif
#endif
#ifdef _MSC_VER
#define RENDER_LOCAL __declspec(thread)
#else
#define RENDER_LOCAL _Thread_local
#endif

typedef struct RasterLine {
  uint8_t regs[PPU_SAVESTATE_REGS_SIZE];
  uint16_t palette[256], oam[256];
  uint8_t high[32];
  const uint16_t *vram;
} RasterLine;
#ifndef SMW_RASTER_FULL_COPY
#define SMW_RASTER_FULL_COPY 0
#endif
static struct {
  const Ppu *ppu;
  uint32_t writes;
  bool tracking, uncertain;
} hardware_raster;
typedef struct OamOwner { int x; uint16_t position, attr; bool valid; } OamOwner;
static OamOwner pending[128];
typedef struct SpriteOwner { int x,y; bool valid, exact; } SpriteOwner;
static SpriteOwner sprite_owners[64];
typedef struct SpriteDraw {
  OamOwner image;
  unsigned slot, high, kind, actor, order;
  int behind[2];
} SpriteDraw;
typedef struct DrawList { SpriteDraw *items; size_t count, capacity; } DrawList;
static DrawList pending_draws;
/* One captured picture: all that drawing it needs. The game thread fills the
 * working one. A detached one can be drawn elsewhere while the game goes on. */
typedef struct Picture {
  RasterLine *own_lines;
  SnesRasterSnapshotStore own_vram_snapshots;
  PpuOverlayCapture own_obj_capture[224], own_bg3_capture[224];
  uint8_t own_frame_ram[0x20000];
  OamOwner own_latched[128];
  DrawList own_latched_draws;
  size_t own_draw_start[129];
  unsigned own_captured;
  int own_native_x;
  bool own_capture_failed, own_level_scene;
  SmwViewport viewport;
  uint32_t *stock;
} Picture;
static RasterLine working_lines[224];
static Picture working={.own_lines=working_lines};
static RENDER_LOCAL Picture *picture=&working;
#define lines (picture->own_lines)
#define vram_snapshots (picture->own_vram_snapshots)
#define obj_capture (picture->own_obj_capture)
#define bg3_capture (picture->own_bg3_capture)
#define frame_ram (picture->own_frame_ram)
#define latched (picture->own_latched)
#define latched_draws (picture->own_latched_draws)
#define draw_start (picture->own_draw_start)
#define captured (picture->own_captured)
#define native_x (picture->own_native_x)
#define capture_failed (picture->own_capture_failed)
#define level_scene (picture->own_level_scene)
static struct {
  bool active;
  unsigned kind, index;
  uint8_t before[512];
  OamOwner exact[128];
  SpriteOwner inferred[64];
} actor_draw;
static bool actors_ran;
/* The view being drawn: the picture's own, or its native part alone. */
static RENDER_LOCAL int view_x;
static RENDER_LOCAL SmwViewport view={256,0,4.0/3};
/* One line's scratch, one copy for each thread that draws lines. */
static RENDER_LOCAL Ppu raster;
static RENDER_LOCAL uint16_t objects[SMW_RENDER_MAX_WIDTH+8];
static RENDER_LOCAL uint16_t object_colors[SMW_RENDER_MAX_WIDTH+8];
static RENDER_LOCAL uint64_t object_order[SMW_RENDER_MAX_WIDTH+8];
static RENDER_LOCAL uint16_t layer_rows[3][SMW_RENDER_MAX_WIDTH+8];
static RENDER_LOCAL uint16_t screen_rows[2][SMW_RENDER_MAX_WIDTH+8];
static bool fast_rows=true;
static uint32_t native_control[256*224];
/* Native speeds are signed 4.4 fixed point: 8 pixels per frame at most. */
enum { MAX_MOTION = 8 };
typedef struct Scene {
  bool valid;
  int camera[2], offset;
  uint16_t scroll[224][2][3], oam[256];
  uint8_t high[32];
  DrawList draws;
} Scene;
static Scene scenes[2], *newer = &scenes[0], *older = &scenes[1];
static double phase = 1;
static int slot_behind[128][2];
static RENDER_LOCAL int camera_behind;
int SmwRendererNativeOffset(void) { return g_smw_video.enabled ? native_x : 0; }
bool SmwRendererIsLevelScene(void) { return level_scene; }
static bool world_layer(unsigned layer) {
  return layer == 0 || (layer == 1 && frame_ram[0x1925] < 32 &&
                       (0x800081feu & (1u << frame_ram[0x1925])));
}
static unsigned read16(const uint8_t *r, unsigned a) { return r[a] | (r[a+1] << 8); }
static bool castle_entrance(void) {
  /* EnterCastleAni selects the large castle gate from DATA_00A625 bit 7.
   * This is the short original entrance scene, not the playable castle. */
  unsigned tileset=frame_ram[0x1931];
  return frame_ram[0x71]==0x0a && tileset<16 && g_rom &&
      (g_rom[0x2625+tileset]&0x80);
}
static bool short_ground_scene(void) {
  unsigned level=frame_ram[0x13bf], tileset=frame_ram[0x1931];
  return !(frame_ram[0x5b]&1) && frame_ram[0x5e]==1 &&
      ((level==0 && tileset==7) || (level==0x28 && tileset==4));
}
static int background_shift(void) {
  if (world_layer(1)) return 0;
  /* $00:F79D: BG2 follows BG1 at zero, full or half speed. Project that
   * camera component from the visible origin, not the embedded 256px view.
   * Otherwise the left clamp drags scenery with Mario until view_x stops
   * growing. The difference retains captured animation/IRQ/HDMA offsets and
   * native integer rounding, with no history to reset on load or resize. */
  unsigned setting = frame_ram[0x1413];
  if (!setting) return view_x;
  if (setting == 1) return 0;
  int camera = read16(frame_ram,0x1a)-camera_behind, origin = camera-view_x;
  return view_x + origin/2 - camera/2;
}
static unsigned rom16(unsigned bank, unsigned a) {
  if (!g_rom || a < 0x8000 || a > 0xfffe || bank > 15) return 0;
  return read16(g_rom, (bank << 15) | (a & 0x7fff));
}
void SmwRendererRecordOam(unsigned slot, int x, uint16_t pos, uint16_t attr) {
  if (slot < 128) {
    pending[slot] = (OamOwner){x, pos, attr, true};
    if (actor_draw.active) actor_draw.exact[slot]=pending[slot];
  }
}
void SmwRendererRecordSprite(unsigned slot, int x, int y, unsigned first, unsigned end) {
  if (slot < 12 && first < end && end <= 256)
    for (unsigned index=first;index<end;index+=4) {
      if (!sprite_owners[index/4].exact)
        sprite_owners[index/4] = (SpriteOwner){x,y,true,false};
      if (actor_draw.active && !actor_draw.inferred[index/4].exact)
        actor_draw.inferred[index/4] = (SpriteOwner){x,y,true,false};
    }
}
void SmwRendererRecordSpriteTile(unsigned piece, int x, int y) {
  /* The draw identifies this exact tile. Adjacent sprites' inferred reserved
   * spans cannot replace it, but callers may still finish its tile/attributes.
   * Bind the final OAM image at NMI just like the other generic graphics. */
  if (piece < 64) {
    sprite_owners[piece] = (SpriteOwner){x,y,true,true};
    if (actor_draw.active) actor_draw.inferred[piece]=sprite_owners[piece];
  }
}
/* Place a completed piece at the signed coordinates of the draw that made it.
 * CODE_01A3DF hides a generic tile above or below the picture by moving it to
 * X=$180 as an 8x8 tile, not to Y=$F0. That X is no offset from the draw, and
 * the 8-bit Y has wrapped onto the picture. Leave such a piece without an
 * owner: its own OAM coordinates then hide it, as on the original. SMW's
 * tiles are 8x8 and 16x16. */
static bool inferred_x(const SpriteOwner *owner,unsigned pos,int *x) {
  int dx=(int8_t)((pos&255)-(owner->x&255));
  int dy=(int8_t)((pos>>8)-(owner->y&255));
  int y=owner->y+dy;
  if (abs(dx)>64 || abs(dy)>64 || y<=-16 || y>=224) return false;
  *x=owner->x+dx;
  return true;
}
static void append_draw(SpriteDraw draw) {
  if (pending_draws.count==pending_draws.capacity) {
    size_t capacity=pending_draws.capacity?pending_draws.capacity*2:128;
    SpriteDraw *items=realloc(pending_draws.items,capacity*sizeof(*items));
    if (!items) abort();
    pending_draws.items=items;pending_draws.capacity=capacity;
  }
  draw.order=(unsigned)pending_draws.count;
  pending_draws.items[pending_draws.count++]=draw;
}
void SmwRendererBeginActor(unsigned kind,unsigned index) {
  SmwRendererEndActor();
  if (kind>1 || index>=(kind?10u:12u)) return;
  memset(&actor_draw,0,sizeof(actor_draw));
  actor_draw.active=true;actor_draw.kind=kind;actor_draw.index=index;
  memcpy(actor_draw.before,g_ram+0x200,sizeof(actor_draw.before));
  actors_ran=true;
}
void SmwRendererEndActor(void) {
  if (!actor_draw.active) return;
  /* Draw helpers often return before callers replace tiles, palette or size.
   * Capture at the object boundary, while its completed image still exists.
   * A later object may reuse these same guest bytes: both host draws survive. */
  for (unsigned slot=0;slot<128;++slot) {
    unsigned pos=read16(g_ram,0x200+slot*4),attr=read16(g_ram,0x202+slot*4);
    if ((pos>>8)==240) continue;
    const OamOwner *exact=&actor_draw.exact[slot];
    int x;
    if (exact->valid) {
      x=exact->x+(int8_t)((pos&255)-(exact->position&255));
    } else {
      if (slot<64) continue;
      const SpriteOwner *owner=&actor_draw.inferred[slot-64];
      if (!owner->valid || (!owner->exact &&
          !memcmp(actor_draw.before+slot*4,g_ram+0x200+slot*4,4))) continue;
      if (!inferred_x(owner,pos,&x)) continue;
    }
    pending[slot]=(OamOwner){x,(uint16_t)pos,(uint16_t)attr,true};
    append_draw((SpriteDraw){pending[slot],slot,g_ram[0x420+slot]&3,
                            actor_draw.kind,actor_draw.index,0,{0}});
  }
  actor_draw.active=false;
}
static int compare_draw(const void *a,const void *b) {
  const SpriteDraw *x=a,*y=b;
  if (x->slot!=y->slot) return x->slot<y->slot?-1:1;
  return x->order<y->order?-1:x->order!=y->order;
}
void SmwRendererResetScene(void) {
  level_scene=false;
  newer->valid=older->valid=false;
  hardware_raster.tracking=false;
  memset(pending,0,sizeof(pending));
  memset(latched,0,sizeof(latched));
  memset(sprite_owners,0,sizeof(sprite_owners));
  actor_draw.active=false;actors_ran=false;
  pending_draws.count=latched_draws.count=0;
  memset(draw_start,0,sizeof(draw_start));
}
void SmwRendererLatchFrame(void) {
  SmwRendererEndActor();
  bool reused_oam=!memcmp(frame_ram+0x200,g_ram+0x200,512);
  /* NMI uploads this scene's scroll and OAM before the next simulation tick.
   * Keep the camera, Map16 and sprite metadata from the same scene. Reading
   * live RAM at scanout instead mixes the next camera with the uploaded tiles,
   * making a clamped viewport move by the changing per-tick camera delta. */
  if (g_smw_video.enabled) memcpy(frame_ram,g_ram,sizeof(frame_ram));
  unsigned mode=g_ram[0x100];
  if (mode==0x13 || mode==0x14) level_scene=true;
  else if (mode!=0x0b && mode!=0x0f && mode!=0x15 && mode!=0x18)
    level_scene=false;
  /* Shared fade modes also serve the title and overworld. Retain the actual
   * outgoing scene until its loader takes over, rather than switching the
   * level to a centered native-width image on the first fade frame. */
  bool fading_level=level_scene && mode!=0x13 && mode!=0x14;
  bool reuse_draws=level_scene && !actors_ran && !pending_draws.count && reused_oam;
  /* SMW's small generic graphics paths do not call FinishOAMWrite. Their
   * GetDrawInfo call identifies the sprite's reserved OAM allocation. Bind
   * the completed pieces before NMI, with signed deltas to that draw origin.
   * Each piece retains its own draw origin: multi-pass sprites such as Yoshi
   * draw the head first, then shift the same sprite's origin for the body.
   * Store the exact final image so later OAM reuse cannot inherit an owner. */
  for (unsigned piece=0;piece<64;++piece) {
    const SpriteOwner *owner=&sprite_owners[piece];
    if (!owner->valid) continue;
    unsigned slot=64+piece, index=piece*4;
    if (pending[slot].valid) continue;
    unsigned pos=read16(g_ram,0x300+index), attr=read16(g_ram,0x302+index);
    if ((pos>>8)==240) continue;
    int x;
    if (!inferred_x(owner,pos,&x)) continue;
    pending[slot]=(OamOwner){x,(uint16_t)pos,(uint16_t)attr,true};
  }
  /* Fade routines reuse the last uploaded OAM without drawing it again. Keep
   * its full coordinates only while that exact image still belongs to this
   * outgoing scene; loaders and save loads clear the association. */
  if (fading_level || reuse_draws) for (unsigned slot=0;slot<128;++slot) {
    if (!pending[slot].valid && latched[slot].valid &&
        latched[slot].position==read16(g_ram,0x200+slot*4) &&
        latched[slot].attr==read16(g_ram,0x202+slot*4))
      pending[slot]=latched[slot];
  }
  memcpy(latched, pending, sizeof(latched));
  memset(pending, 0, sizeof(pending));
  memset(sprite_owners,0,sizeof(sprite_owners));
  if (!reuse_draws) {
    DrawList swap=latched_draws;latched_draws=pending_draws;pending_draws=swap;
    if (latched_draws.count>1)
      qsort(latched_draws.items,latched_draws.count,sizeof(SpriteDraw),compare_draw);
    size_t next=0;
    for (unsigned slot=0;slot<=128;++slot) {
      while (next<latched_draws.count && latched_draws.items[next].slot<slot) ++next;
      draw_start[slot]=next;
    }
  }
  pending_draws.count=0;actors_ran=false;
}
/* A pattern byte as eight pixels in memory order, one bit in each byte; the
 * second table is for flipped tiles. Filled before the first picture. */
static uint64_t spread[2][256];
static void fill_spread(void) {
  for(int value=0;value<256;++value) for(int flip=0;flip<2;++flip) {
    uint8_t bytes[8];
    for(int x=0;x<8;++x) bytes[x]=(value>>(flip?x:7-x))&1;
    memcpy(&spread[flip][value],bytes,sizeof(bytes));
  }
}
/* The slot that took the newest capture, or -1 while the game still has it. */
static int taken=-1;
void SmwRendererBeginFrame(void) {
  taken=-1;
  if (!spread[0][1]) fill_spread();
  captured = 0;
  hardware_raster.tracking=false;
  if (!g_smw_video.enabled) return;
  capture_failed = !SnesRasterSnapshotBegin(&vram_snapshots, 0x10000, 224);
  native_x = g_smw_viewport.extra;
  if (level_scene)
    native_x = SmwLevelViewOffset(g_smw_viewport, read16(frame_ram, 0x1a), frame_ram[0x5b], frame_ram[0x5e]);
  if (level_scene && castle_entrance()) native_x=g_smw_viewport.width-256;
}
void SmwRendererBeginHardwareRaster(const Ppu *p) {
  hardware_raster.tracking=false;
#if SMW_RASTER_TRACK_WRITES && !SNESRECOMP_TRACE
  if(p) {
    hardware_raster.ppu=p;hardware_raster.writes=p->vramWriteCount;
    hardware_raster.uncertain=true;
    hardware_raster.tracking=!p->widescreenLineEnhancer;
  }
#else
  (void)p;
#endif
}
void SmwRendererEndHardwareRaster(void) { hardware_raster.tracking=false; }
void SmwRendererHardwareVramChanged(void) { hardware_raster.uncertain=true; }
void SmwRendererCaptureLine(const Ppu *p, int line) {
  if (!p || capture_failed || !g_smw_video.enabled || line < 1 || line > 224) return;
  RasterLine *l = &lines[line-1];
  obj_capture[line-1] = p->overlayCaptures[kPpuOverlaySource_Obj];
  bg3_capture[line-1] = p->overlayCaptures[kPpuOverlaySource_Bg3];
  memcpy(l->regs, p, sizeof(l->regs));
  memcpy(l->palette, p->cgram, sizeof(l->palette));
  memcpy(l->oam, p->oam, sizeof(l->oam));
  memcpy(l->high, p->highOam, sizeof(l->high));
  /* Only the title-owned raster proves no writes. IRQ/native hooks mark the
   * interval uncertain; direct callers, callbacks and trace builds compare. */
#if SMW_RASTER_TRACK_WRITES
  if(p!=hardware_raster.ppu || p->widescreenLineEnhancer)hardware_raster.tracking=false;
  if(!SMW_RASTER_FULL_COPY && hardware_raster.tracking && !hardware_raster.uncertain &&
      captured && hardware_raster.writes==p->vramWriteCount)
    l->vram=vram_snapshots.images[vram_snapshots.count-1];
  else
#endif
    l->vram = SnesRasterSnapshotCapture(&vram_snapshots, p->vram, !SMW_RASTER_FULL_COPY);
#if SMW_RASTER_TRACK_WRITES
  hardware_raster.writes=p->vramWriteCount;hardware_raster.uncertain=false;
#endif
  if (!l->vram) { capture_failed = true; return; }
  ++captured;
}
SmwRasterStats SmwRendererGetRasterStats(void) {
  return (SmwRasterStats){vram_snapshots.copied_bytes,
      vram_snapshots.allocated * vram_snapshots.image_bytes, 224*sizeof(RasterLine),
      vram_snapshots.compared_bytes, vram_snapshots.count};
}

void SmwRendererSetPhase(double alpha) { phase=alpha; }
void SmwRendererCompleteFrame(void) {
  Scene *scene=older;older=newer;newer=scene;
  scene->valid=g_smw_video.enabled && !capture_failed && captured==224;
  if (!scene->valid) return;
  for (int axis=0;axis<2;++axis) scene->camera[axis]=(int16_t)read16(frame_ram,0x1a+axis*2);
  scene->offset=native_x;
  for (int y=0;y<224;++y) {
    memcpy(&raster,lines[y].regs,sizeof(lines[y].regs));
    memcpy(scene->scroll[y][0],raster.hScroll,sizeof(scene->scroll[y][0]));
    memcpy(scene->scroll[y][1],raster.vScroll,sizeof(scene->scroll[y][1]));
  }
  memcpy(scene->oam,lines[0].oam,sizeof(scene->oam));
  memcpy(scene->high,lines[0].high,sizeof(scene->high));
  if (scene->draws.capacity<latched_draws.count) {
    SpriteDraw *items=realloc(scene->draws.items,latched_draws.count*sizeof(*items));
    if (!items) abort();
    scene->draws.items=items;scene->draws.capacity=latched_draws.count;
  }
  scene->draws.count=latched_draws.count;
  if (latched_draws.count)
    memcpy(scene->draws.items,latched_draws.items,latched_draws.count*sizeof(SpriteDraw));
}
static int wrapped(int delta,int size) { return ((delta+size/2)&(size-1))-size/2; }
static int behind(int delta) { return (int)lround((1-phase)*delta); }
static int scroll_behind(int y,int axis,int layer) {
  int delta=wrapped(newer->scroll[y][axis][layer]-older->scroll[y][axis][layer],1024);
  return abs(delta)>MAX_MOTION?0:behind(delta);
}
static bool sprite_moved(int dx,int dy,const int pan[2]) {
  return abs(dx+pan[0])<=MAX_MOTION && abs(dy+pan[1])<=MAX_MOTION;
}
static int oam_x(const Scene *scene,unsigned slot) {
  return (scene->oam[slot*2]&255)-(((scene->high[slot/4]>>((slot%4)*2))&1)<<8);
}
static bool prepare_between(void) {
  if (phase>=1 || !newer->valid || !older->valid || g_ppu->extraObjectCount) return false;
  const int pan[2]={newer->camera[0]-older->camera[0],newer->camera[1]-older->camera[1]};
  if (abs(pan[0])>MAX_MOTION || abs(pan[1])>MAX_MOTION) return false;
  /* A piece without an earlier position of its own moves with the level. */
  for (unsigned slot=0;slot<128;++slot) {
    unsigned now=newer->oam[slot*2]>>8, before=older->oam[slot*2]>>8;
    int dx=wrapped(oam_x(newer,slot)-oam_x(older,slot),512), dy=wrapped((int)now-(int)before,256);
    bool same=before!=240 && sprite_moved(dx,dy,pan);
    slot_behind[slot][0]=behind(same?dx:-pan[0]);
    slot_behind[slot][1]=behind(same?dy:-pan[1]);
  }
  for (size_t i=0;i<latched_draws.count;++i) {
    SpriteDraw *draw=&latched_draws.items[i];
    int best=2*MAX_MOTION+1, dx=-pan[0], dy=-pan[1];
    for (size_t j=0;j<older->draws.count;++j) {
      const SpriteDraw *old=&older->draws.items[j];
      if (old->slot!=draw->slot || old->kind!=draw->kind || old->actor!=draw->actor) continue;
      int x=draw->image.x-old->image.x;
      int y=wrapped((draw->image.position>>8)-(old->image.position>>8),256);
      int distance=abs(x+pan[0])+abs(y+pan[1]);
      if (!sprite_moved(x,y,pan) || distance>=best) continue;
      best=distance;dx=x;dy=y;
    }
    draw->behind[0]=behind(dx);draw->behind[1]=behind(dy);
  }
  return true;
}

bool SmwRendererMapTile(const uint8_t *ram, unsigned layer, int x, int y, uint16_t *tile) {
  unsigned mode = ram[0x1925];
  if (layer > 1 || mode >= 32 || x < 0 || y < 0) return false;
  bool vertical = (ram[0x5b] & (1u << layer)) != 0;
  unsigned screen, index;
  if (vertical) {
    if (x >= 512 || y >= 0x1c00) return false;
    screen = (unsigned)y >> 8;
    index = ((x >> 8) * 256) + ((y & 255) >> 4) * 16 + ((x & 255) >> 4);
  } else {
    /* A room narrower than the view may run on past its last screen: SMW's
     * own objects spill into the next one. Show what the level built there. */
    if (x >= ((int)ram[0x5e] + 1) * 256 || y >= 432) return false;
    screen = (unsigned)x >> 8;
    index = (y >> 4) * 16 + ((x & 255) >> 4);
  }
  unsigned table = rom16(0, (layer ? 0xbde8 : 0xbda8) + mode * 2);
  if (!table) return false;
  unsigned low = rom16(0, table + screen * 3);
  /* Vanilla tables address parallel $7E/$7F Map16 planes. */
  if (low < 0xc800 || low + index > 0xffff) return false;
  unsigned block = ram[low+index] | (ram[0x10000+low+index] << 8);
  if (block >= 512) return false;
  unsigned address = read16(ram, 0xfbe + block * 2);
  /* $05877E rewrites the eight pipe pointers for the strip being streamed.
   * That temporary table is not valid for other screens in the expanded view.
   * Select the same ROM variant by this pipe's world screen, independently of
   * camera direction. Vertical levels retain their native, fixed pointers;
   * tilesets >= $10 use background definitions rather than these pipe tiles. */
  if (!vertical && ram[0x1931] < 0x10 && block >= 0x133 && block <= 0x13a)
    address = rom16(5, 0x8776 + (((unsigned)x >> 8) & 3) * 2) + (block - 0x133) * 8;
  address += (x & 8 ? 4 : 0) + (y & 8 ? 2 : 0);
  if (address < 0x8000 || address > 0xfffe) return false;
  *tile = (uint16_t)rom16(ram[0x1931] >= 0x10 ? 5 : 13, address);
  return true;
}
static unsigned tile_pixel(const uint16_t *vram, unsigned address, int x, int y, int bpp) {
  unsigned a = (address + y) & 0x7fff;
  unsigned shift = 7 - x;
  unsigned bits = vram[a] >> shift;
  unsigned pixel = (bits & 1) | ((bits >> 7) & 2);
  if (bpp == 4) {
    bits = vram[(a + 8) & 0x7fff] >> shift;
    pixel |= ((bits & 1) << 2) | ((bits >> 5) & 8);
  }
  return pixel;
}

static bool window_condition(unsigned mode, bool inside) {
  return mode == 3 || (mode == 1 && !inside) || (mode == 2 && inside);
}

static unsigned pixel_colour(const uint16_t *palette,uint16_t pixel,int x) {
  unsigned layer=(pixel>>8)&15;
  if(g_ppu->extraObjectCount && (layer==4 || layer==6) && (object_colors[x]&0x8000))
    return object_colors[x]&0x7fff;
  return palette[pixel&255];
}
static uint32_t colour(const Ppu *p, const uint16_t *palette, const uint8_t *brightness, uint16_t main,
                       uint16_t sub, bool inside, int x) {
  unsigned rgb = pixel_colour(palette,main,x), layer = (main >> 8) & 15;
  bool clipped = window_condition(p->cgwsel >> 6, inside);
  bool math = !window_condition((p->cgwsel >> 4) & 3, inside) &&
              ((p->cgadsub & 63) & (1u << layer));
  unsigned other = p->fixedColor;
  bool half = math && (p->cgadsub & 64) && !clipped;
  if (math && (p->cgwsel & 2)) {
    if ((sub & 255) != 0) other = pixel_colour(palette,sub,x);
    else half = false;
  }
  uint32_t result = 0;
  for (int component = 0; component < 3; ++component) {
    int c = clipped ? 0 : (rgb >> (component * 5)) & 31;
    if (math) {
      int second = (other >> (component * 5)) & 31;
      c += p->cgadsub & 128 ? -second : second;
      if (c < 0) c = 0;
      if (half) c /= 2;
      if (c > 31) c = 31;
    }
    c = brightness[c];
    result |= (uint32_t)c << (16 - component * 8);
  }
  return result;
}

static bool window(const Ppu *p, int layer, int x) {
  unsigned flags = (p->windowsel >> (layer*4)) & 15;
  if (!(flags&10)) return false;
  int left = -view_x, right = view.width-view_x-1;
  int l1 = p->window1left ? p->window1left : left;
  int r1 = p->window1right == 255 ? right : p->window1right;
  int l2 = p->window2left ? p->window2left : left;
  int r2 = p->window2right == 255 ? right : p->window2right;
  bool a = (x >= l1 && x <= r1) != ((flags&1)!=0);
  bool b = (x >= l2 && x <= r2) != ((flags&4)!=0);
  if (!(flags&2)) return (flags&8) && b;
  if (!(flags&8)) return a;
  switch ((p->wbgobjlog >> (layer*2)) & 3) {
    case 0: return a || b; case 1: return a && b;
    case 2: return a != b; default: return a == b;
  }
}
static uint16_t background(const Ppu *p, const RasterLine *l, unsigned layer, int x, int y, int shift) {
  static const unsigned low[] = {8,7,1}, high[] = {12,11,3};
  /* Blocks belong to the screen: they start at the native left edge and at
   * scanline 1, whatever the layer's scroll or parallax projection. */
  if (p->mosaic & (1u << layer)) {
    int m = (p->mosaic >> 4) + 1;
    x -= ((x % m) + m) % m;
    y -= (y - 1) % m;
  }
  x += shift;
  /* The entrance is a fixed scene. Keep its building at the right edge and
   * continue the original left grass strip across the exposed foreground. */
  if(layer==0 && x<0 && castle_entrance()) {
    /* Only the ground continues to the left. The original edge column also
     * contains the bush tips above scanline 208; repeating those makes a
     * conspicuous row of identical bushes across the added view. */
    if(y<=208)return 0;
    x&=15;
  }
  /* Continue a complete grass/dirt column from inside the original view
   * before tile lookup, rather than depending on margin Map16 staging.
   * Sampling only below the ground line leaves bushes and trees in place. */
  if(layer==0 && x>=256 && short_ground_scene() && y+p->vScroll[0]>=384)
    x=240+((x+p->hScroll[0])&15)-p->hScroll[0];
  /* Preserve the native groups: lives/bonus at left, reserve box centered,
   * TIME/coins/score at right. Sample their original tiles without stretching
   * glyphs or depending on the gameplay camera's position at a level edge. */
  if (layer == 2 && y <= 40) {
    int sx = x + view_x, width = view.width;
    if (sx < 112) x = sx;
    else if (sx >= width - 112) x = sx - (width - 256);
    else if (sx >= view.extra + 112 && sx < view.extra + 144)
      x = sx - view.extra;
    else return 0;
  }
  if (layer == 2 && (y <= 40 || frame_ram[0x1426]) && (x < 0 || x >= 256)) return 0;
  if(layer==2 && y>=1 && y<=224) {
    const PpuOverlayCapture *capture=&bg3_capture[y-1];
    if((capture->flags&kPpuOverlayFlag_RemoveFromGame) && x>=capture->x0 && x<capture->x1 &&
       y>=capture->y0 && y<capture->y1)return 0;
  }
  unsigned tile_shift = PPU_bigTiles(p, layer) ? 4 : 3;
  int size = 1 << tile_shift;
  int bpp = layer == 2 ? 2 : 4;
  int px = (x + p->hScroll[layer]) & 1023;
  int py = (y + p->vScroll[layer]) & 1023;
  unsigned sc = p->bgXsc[layer], tx = (unsigned)px>>tile_shift, ty = (unsigned)py>>tile_shift;
  unsigned addr = (sc & 0xfc)*256 + (tx&31) + (ty&31)*32;
  if ((sc&1) && (tx&32)) addr += 1024;
  if ((sc&2) && (ty&32)) addr += sc&1 ? 2048 : 1024;
  uint16_t tile = l->vram[addr&0x7fff];
  if ((x < 0 || x >= 256) && world_layer(layer) && size == 8) {
    int camx = read16(frame_ram,0x1a+layer*4), camy = read16(frame_ram,0x1c+layer*4);
    int dx = ((p->hScroll[layer]-camx+512)&1023)-512;
    int dy = ((p->vScroll[layer]-camy+512)&1023)-512;
    int wx = camx+x+dx, wy = camy+y+dy;
    if (!SmwRendererMapTile(frame_ram,layer,wx,wy,&tile)) return 0;
    if (layer == 1 && frame_ram[0x1931] == 3) tile |= 0x1000;
    px = wx; py = wy;
  }
  int cx = px&(size-1), cy = py&(size-1);
  if (tile&0x4000) cx = size-1-cx;
  if (tile&0x8000) cy = size-1-cy;
  unsigned number = ((tile&1023) + (cx>>3) + ((cy>>3)<<4))&1023;
  unsigned base = ((p->bgTileAdr>>(layer*4))&15)*4096;
  unsigned pixel = tile_pixel(l->vram,base+number*(bpp*4),cx&7,cy&7,bpp);
  if (!pixel) return 0;
  unsigned priority = tile&0x2000 ? high[layer] : low[layer];
  if (layer == 2 && (tile&0x2000) && (p->bgmode&8)) priority = 15;
  return (priority<<12)|(layer<<8)|(((tile>>10)&7)*(1u<<bpp))|pixel;
}
static inline void tagged_pixels(uint64_t eight,unsigned tag,uint16_t *out) {
  uint8_t bytes[8];
  uint16_t pixels[8];
  memcpy(bytes,&eight,sizeof(bytes));
  for(int i=0;i<8;++i) pixels[i]=bytes[i];
  for(int i=0;i<8;++i) out[i]=(uint16_t)(pixels[i]?pixels[i]|tag:0);
}
/* background() for a run of columns that needs none of its special cases:
 * one map and pattern read for each tile instead of each pixel. */
static void background_span(const Ppu *p,const RasterLine *l,unsigned layer,int x,int y,
                            int count,uint16_t *out) {
  static const unsigned low[]={8,7,1}, high[]={12,11,3};
  const int bpp=layer==2?2:4;
  const unsigned sc=p->bgXsc[layer], base=((p->bgTileAdr>>(layer*4))&15)*4096;
  const int py=(y+p->vScroll[layer])&1023;
  const bool world=world_layer(layer);
  int wx=0,wy=0;
  if(world) {
    int camx=read16(frame_ram,0x1a+layer*4), camy=read16(frame_ram,0x1c+layer*4);
    wx=camx+((p->hScroll[layer]-camx+512)&1023)-512;
    wy=camy+y+((p->vScroll[layer]-camy+512)&1023)-512;
  }
  const unsigned ty=(unsigned)py>>3, second=sc&1?1024:0;
  const unsigned map=(sc&0xfc)*256+(ty&31)*32+((sc&2) && (ty&32)?second+1024:0);
  const uint16_t *vram=l->vram;
  while(count>0) {
    int px=(x+p->hScroll[layer])&1023, cx=px&7, run=8-cx;
    if(run>count) run=count;
    /* Only the native picture's columns are surely in the game's tilemap. */
    bool outside=false;
    if(world) {
      outside=x<0 || x>=256;
      if(x<0 && run>-x) run=-x;
      else if(!outside && run>256-x) run=256-x;
    }
    const unsigned tx=(unsigned)px>>3;
    uint16_t tile=vram[(map+(tx&31)+(tx&32?second:0))&0x7fff];
    bool found=true;
    if(outside) {
      found=SmwRendererMapTile(frame_ram,layer,wx+x,wy,&tile);
      if(layer==1 && frame_ram[0x1931]==3) tile|=0x1000;
    }
    unsigned plane0=0,plane1=0;
    if(found) {
      int cy=tile&0x8000?7-(py&7):py&7;
      unsigned a=base+(tile&1023)*(bpp*4)+cy;
      plane0=vram[a&0x7fff];
      if(bpp==4) plane1=vram[(a+8)&0x7fff];
    }
    if(!(plane0|plane1)) {
      if(run==8) memset(out,0,8*sizeof(*out));
      else for(int i=0;i<run;++i) out[i]=0;
    }
    else {
      unsigned priority=tile&0x2000?high[layer]:low[layer];
      if(layer==2 && (tile&0x2000) && (p->bgmode&8)) priority=15;
      const unsigned tag=(priority<<12)|(layer<<8)|(((tile>>10)&7)<<bpp);
      const uint64_t *bits=spread[(tile>>14)&1];
      const uint64_t eight=bits[plane0&255]|bits[plane0>>8]<<1|
          bits[plane1&255]<<2|bits[plane1>>8]<<3;
      if(run==8) tagged_pixels(eight,tag,out);
      else {
        uint16_t pixels[8];
        tagged_pixels(eight,tag,pixels);
        for(int i=0;i<run;++i) out[i]=pixels[cx+i];
      }
    }
    x+=run;out+=run;count-=run;
  }
}
static void background_row(const Ppu *p,const RasterLine *l,unsigned layer,int y,int shift,
                           int width,uint16_t *out) {
  bool plain=fast_rows && !(p->mosaic&(1u<<layer)) && !PPU_bigTiles(p,layer) &&
      !(layer==0 && (castle_entrance() || short_ground_scene())) &&
      !(layer==2 && (bg3_capture[y-1].flags&kPpuOverlayFlag_RemoveFromGame));
  if(!plain) {
    for(int sx=0;sx<width;++sx) out[sx]=background(p,l,layer,sx-view_x,y,shift);
    return;
  }
  if(layer==2 && y<=40) {
    /* The anchored HUD groups, as background() places them. */
    memset(out,0,width*sizeof(*out));
    background_span(p,l,layer,112,y,32,out+view.extra+112);
    background_span(p,l,layer,144,y,112,out+width-112);
    background_span(p,l,layer,0,y,112,out);
  } else if(layer==2 && frame_ram[0x1426]) {
    memset(out,0,width*sizeof(*out));
    background_span(p,l,layer,0,y,256,out+view_x);
  } else background_span(p,l,layer,shift-view_x,y,width,out);
}
/* OAMADD selects the frontmost sprite while priority rotation is on. */
static unsigned first_object(const Ppu *p) { return PPU_objPriority(p)?p->oamaddl>>1:0; }
static const int sprite_sizes[8][2]={{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
static void sprite_piece(const Ppu *p,const RasterLine *l,int y,unsigned slot,
                         unsigned pos,unsigned attr,unsigned hi,int x,int rise) {
  const PpuOverlayCapture *capture = &obj_capture[y];
  bool remove = (capture->flags & kPpuOverlayFlag_RemoveFromGame) &&
      y >= capture->y0 && y < capture->y1 &&
      slot >= capture->oamFirst && slot < capture->oamFirst + capture->oamCount;
  int size=sprite_sizes[p->obsel>>5][(hi>>1)&1];
  int top=pos>>8, row=(y+rise-top)&255;
  if (row>=size) return;
  /* A piece parked below the picture must not wrap onto its first lines. */
  if (y+rise<0 && top+size<=256) return;
  /* $00:9Dxx DrawReserveItem owns OAM 56 (or 0 in the boss variant).
   * Verify its native position and current tile before moving it. */
  static const uint8_t item_tiles[4]={0x24,0x26,0x48,0x0e};
  unsigned item=frame_ram[0xdc2];
  /* Overlay regions use native coordinates, before HUD relocation. */
  int capture_x=x;
  if ((slot==56 || slot==0) && pos==0x0f78 && item>=1 && item<=4 &&
      (attr&255)==item_tiles[item-1]) x += view.extra-view_x;
  if(attr&0x8000) row=size-1-row;
  unsigned base=(p->obsel&7)*8192;
  if(attr&256) base+=(((p->obsel>>3)&3)+1)*4096;
  unsigned palette=128+((attr>>9)&7)*16;
  unsigned priority=((attr>>12)&3)*4+2;
  unsigned layer=attr&0x800?4:6;
  for(int col=0;col<size;++col) {
    if(remove && capture_x+col >= capture->x0 && capture_x+col < capture->x1) continue;
    int dest=x+col+view_x;
    if(dest<0 || dest>=view.width) continue;
    int cx=attr&0x4000?size-1-col:col;
    unsigned tile=(((((attr&255)>>4)+row/8)&15)<<4)|(((attr&15)+cx/8)&15);
    unsigned pixel=tile_pixel(l->vram,base+tile*16,cx&7,row&7,4);
    if(pixel) {
      objects[dest]=(priority<<12)|(layer<<8)|palette|pixel;
      if(g_ppu->extraObjectCount)object_order[dest]=(uint64_t)((slot-first_object(p))&127)<<32;
    }
  }
}
/* The OAM slots, last drawn first, that can touch lines `begin` to `end`. */
typedef struct SlotList { uint8_t slots[128]; int count; } SlotList;
static void list_slots(int begin,int end,bool between,SlotList *list) {
  const RasterLine *l=&lines[begin];
  Ppu regs;
  memcpy(&regs,l->regs,sizeof(l->regs));
  /* All lines must agree on the sprites, their sizes and their order. */
  bool same=!between;
  const unsigned first=first_object(&regs);
  for(int y=begin+1;y<end && same;++y) {
    Ppu other;
    memcpy(&other,lines[y].regs,sizeof(lines[y].regs));
    same=other.obsel==regs.obsel && first_object(&other)==first &&
        !memcmp(lines[y].oam,l->oam,sizeof(l->oam)) &&
        !memcmp(lines[y].high,l->high,sizeof(l->high));
  }
  if(!same) { list->count=-1;return; }
  list->count=0;
  for(int rank=127;rank>=0;--rank) {
    const unsigned slot=(first+rank)&127;
    if(draw_start[slot]==draw_start[slot+1]) {
      const int size=sprite_sizes[regs.obsel>>5][(l->high[slot/4]>>((slot%4)*2+1))&1];
      if((int)((begin-(l->oam[slot*2]>>8))&255)>=size &&
         (int)(((l->oam[slot*2]>>8)-begin)&255)>=end-begin) continue;
    }
    list->slots[list->count++]=(uint8_t)slot;
  }
}
static void sprites(const Ppu *p, const RasterLine *l, int y, bool between,const SlotList *list) {
  static const int still[2];
  memset(objects,0,view.width*sizeof(*objects));
  if(g_ppu->extraObjectCount) {
    memset(object_colors,0,view.width*sizeof(*object_colors));
    memset(object_order,0xff,view.width*sizeof(*object_order));
  }
  const unsigned first=first_object(p);
  const int slots=list->count<0?128:list->count;
  for (int i=0;i<slots;++i) {
    unsigned slot=list->count<0?(first+127-i)&127:list->slots[i];
    unsigned pos=l->oam[slot*2],attr=l->oam[slot*2+1];
    unsigned hi=(l->high[slot/4]>>((slot%4)*2))&3;
    bool captured_native=false;
    for (size_t i=draw_start[slot];i<draw_start[slot+1];++i) {
      const SpriteDraw *draw=&latched_draws.items[i];
      const int *lag=between?draw->behind:still;
      const bool same=draw->image.position==pos && draw->image.attr==attr && draw->high==hi;
      if (same) captured_native=true;
      if (!between && (int)((y-(draw->image.position>>8))&255)>=
          sprite_sizes[p->obsel>>5][(draw->high>>1)&1]) continue;
      sprite_piece(p,l,y,slot,draw->image.position,draw->image.attr,draw->high,
                   draw->image.x-lag[0],lag[1]);
    }
    if (captured_native) continue;
    /* Most sprites are on other lines. */
    if (!between && (int)((y-(pos>>8))&255)>=sprite_sizes[p->obsel>>5][(hi>>1)&1]) continue;
    int x=(pos&255)-((hi&1)<<8);
    const OamOwner *owner=&latched[slot];
    if (owner->valid && owner->position==pos && owner->attr==attr) x=owner->x;
    else if (x+sprite_sizes[p->obsel>>5][(hi>>1)&1]<=0 || x>=256) continue;
    const int *lag=between?slot_behind[slot]:still;
    sprite_piece(p,l,y,slot,pos,attr,hi,x-lag[0],lag[1]);
  }
  if((p->bgmode&7)==7 && (frame_ram[0xd9b]&0x80)) {
    /* CODE_03C0C6 draws this decorative lava surface into OAM 108..127.
     * Continue its animated 256px pattern outside the original projection;
     * gameplay objects and the native image retain their original positions. */
    for(int slot=127;slot>=108;--slot) {
      unsigned pos=l->oam[slot*2],attr=l->oam[slot*2+1];
      unsigned hi=(l->high[slot/4]>>((slot%4)*2))&3;
      unsigned tile=attr&255;
      if((pos>>8)!=0xc4 || tile<0x68 || tile>0x6e || (tile&1) || hi!=2)continue;
      int x=pos&255;
      for(int copy=-((view_x+255)/256);copy<=(view.width-view_x+255)/256;++copy)
        if(copy)sprite_piece(p,l,y,slot,pos,attr,hi,x+copy*256,0);
    }
  }
  if(g_ppu->extraObjectCount)PpuComposeExtraObjects(g_ppu->extraObjects,g_ppu->extraObjectCount,
      y,-view_x,(size_t)view.width,first,objects,object_colors,object_order);
}
static uint32_t compose(const Ppu *p, const RasterLine *l, const uint8_t *brightness,
                        const uint16_t *bg, uint16_t object, int x) {
  uint16_t screens[2]={0x500,0x500};
  for(int sub=0;sub<2;++sub) {
    for(int layer=0;layer<3;++layer) {
      if(!(p->screenEnabled[sub]&(1u<<layer))) continue;
      if((p->screenWindowed[sub]&(1u<<layer)) && window(p,layer,x)) continue;
      if(bg[layer]>screens[sub]) screens[sub]=bg[layer];
    }
    if((p->screenEnabled[sub]&16) &&
       (!(p->screenWindowed[sub]&16) || !window(p,4,x)) &&
       object>screens[sub]) screens[sub]=object;
  }
  return colour(p,l->palette,brightness,screens[0],screens[1],window(p,5,x),x+view_x);
}
/* The frontmost pixel of the enabled layers for the columns from `first`. */
static void screen_row(unsigned enabled,int first,int end,uint16_t *out) {
  /* Whole groups of eight, which compilers turn into vector instructions. The
   * rows are longer than any view, so the spare columns do no harm. */
  const int count=(end-first+7)/8*8;
  out+=first;
  for(int x=0;x<count;++x) out[x]=0x500;
  for(int layer=0;layer<5;++layer) {
    if(layer==3 || !(enabled&(1u<<layer))) continue;
    const uint16_t *row=(layer==4?objects:layer_rows[layer])+first;
    for(int x=0;x<count;++x) out[x]=row[x]>out[x]?row[x]:out[x];
  }
}
/* The components of a colour ten bits apart, so one addition does all three. */
#define APART 0x01f07c1fu
#define CARRY 0x02008020u
static uint32_t apart(unsigned c) { return (c&31)|(c&0x3e0)<<5|(uint32_t)(c&0x7c00)<<10; }
typedef struct BlendTable {
  uint16_t palette[256];
  uint32_t rgb[256];          /* finished colours */
  uint32_t parts[256];        /* apart(palette) */
  uint32_t behind[256];       /* the backdrop with a sub-screen pixel */
  uint32_t red[32], green[32], blue[32];
  int light, behind_rules;
} BlendTable;
static uint32_t blend(const BlendTable *t,uint32_t a,uint32_t b,bool subtract,bool half) {
  uint32_t c;
  if(subtract) {
    c=(a|CARRY)-b;
    uint32_t positive=c&CARRY;
    c&=positive-(positive>>5);
    if(half) c=c>>1&0x00f03c0fu;
  } else {
    c=a+b;
    if(half) c=c>>1&APART;
    else { uint32_t over=c&CARRY;c=(c|(over-(over>>5)))&APART; }
  }
  return t->red[c&31]|t->green[c>>10&31]|t->blue[c>>20&31];
}
/* A run of columns that no window edge crosses: the rules are the same for all. */
static void compose_run(const Ppu *p,BlendTable *t,unsigned main_layers,unsigned sub_layers,
                        bool inside,int first,int end,uint32_t *dst) {
  const bool clipped=window_condition(p->cgwsel>>6,inside);
  const unsigned math=window_condition((p->cgwsel>>4)&3,inside)?0:p->cgadsub&63;
  const bool add_sub=math && (p->cgwsel&2);
  const bool subtract=(p->cgadsub&128)!=0, half=(p->cgadsub&64) && !clipped;
  screen_row(main_layers,first,end,screen_rows[0]);
  if(add_sub) screen_row(sub_layers,first,end,screen_rows[1]);
  if(!math) {
    if(clipped) memset(dst+first,0,(end-first)*sizeof(*dst));
    else for(int x=first;x<end;++x) dst[x]=t->rgb[screen_rows[0][x]&255];
    return;
  }
  const uint32_t fixed=apart(p->fixedColor);
  const bool behind=(math&0x20)!=0;
  if(behind) {
    /* Most of a level's sky: the backdrop with the scenery added to it. */
    const uint32_t backdrop=clipped?0:t->parts[0];
    const int rules=1|subtract<<1|half<<2|clipped<<3;
    if(add_sub && t->behind_rules!=rules) {
      t->behind_rules=rules;
      for(int i=0;i<256;++i) t->behind[i]=blend(t,backdrop,t->parts[i],subtract,half);
    }
    t->behind[0]=blend(t,backdrop,fixed,subtract,half && !add_sub);
  }
  for(int x=first;x<end;++x) {
    const unsigned main=screen_rows[0][x], sub=add_sub?screen_rows[1][x]&255:0;
    if(behind && main==0x500) dst[x]=t->behind[sub];
    else if(!(math&(1u<<((main>>8)&15)))) dst[x]=clipped?0:t->rgb[main&255];
    else dst[x]=blend(t,clipped?0:t->parts[main&255],sub?t->parts[sub]:fixed,subtract,
                      half && (sub || !add_sub));
  }
}
static void compose_row(const Ppu *p,const RasterLine *l,const uint8_t *brightness,
                        int width,uint32_t *dst) {
  if(!fast_rows || g_ppu->extraObjectCount) {
    for(int sx=0;sx<width;++sx) {
      const uint16_t bg[3]={layer_rows[0][sx],layer_rows[1][sx],layer_rows[2][sx]};
      dst[sx]=compose(p,l,brightness,bg,objects[sx],sx-view_x);
    }
    return;
  }
  /* The palette rarely changes between lines. */
  static RENDER_LOCAL BlendTable table;
  const int light=1+(p->inidisp&15);
  if(table.light!=light || memcmp(table.palette,l->palette,sizeof(table.palette))) {
    memcpy(table.palette,l->palette,sizeof(table.palette));
    table.light=light;
    table.behind_rules=0;
    for(int i=0;i<32;++i) {
      table.red[i]=(uint32_t)brightness[i]<<16;
      table.green[i]=(uint32_t)brightness[i]<<8;
      table.blue[i]=brightness[i];
    }
    for(int i=0;i<256;++i) {
      const unsigned c=l->palette[i];
      table.parts[i]=apart(c);
      table.rgb[i]=table.red[c&31]|table.green[c>>5&31]|table.blue[c>>10&31];
    }
  }
  /* Cut the line where a window begins or ends. */
  int cuts[6]={0,width}, count=2;
  if(p->windowsel&0xaaaaaa) {
    const int edges[4]={p->window1left,p->window1right+1,p->window2left,p->window2right+1};
    for(int i=0;i<4;++i) {
      int at=edges[i]+view_x, place=count;
      if(at<=0 || at>=width) continue;
      while(cuts[place-1]>at) { cuts[place]=cuts[place-1];--place; }
      cuts[place]=at;++count;
    }
  }
  const unsigned windowed=p->screenWindowed[0]|p->screenWindowed[1];
  for(int i=0;i+1<count;++i) {
    if(cuts[i]==cuts[i+1]) continue;
    const int x=cuts[i]-view_x;
    unsigned hidden=0;
    for(int layer=0;layer<5;++layer)
      if((windowed&(1u<<layer)) && window(p,layer,x)) hidden|=1u<<layer;
    compose_run(p,&table,p->screenEnabled[0]&~(p->screenWindowed[0]&hidden),
                p->screenEnabled[1]&~(p->screenWindowed[1]&hidden),window(p,5,x),
                cuts[i],cuts[i+1],dst);
  }
}
void SmwRendererSetFastRows(bool fast) { fast_rows=fast; }
bool SmwRendererOwnsLine(const Ppu *p) {
#if SMW_RENDER_PARALLEL
  static int diagnostics=-1;
  if(diagnostics<0) {
    const char *directory=getenv("SMW_RENDER_DIAGNOSTICS");
    diagnostics=directory && *directory;
  }
  return !diagnostics && g_smw_video.enabled && !capture_failed && (p->bgmode&7)==1;
#else
  (void)p;
  return false;
#endif
}
typedef struct DrawJob {
  Picture *picture;
  uint8_t *pixels;
  const uint8_t *stock;
  size_t pitch;
  /* The columns drawn, and the whole surface they are part of. */
  SmwViewport view;
  int view_x, left, surface_width, camera_behind;
  bool control, between, composed;
} DrawJob;
static void draw_lines(void *context,size_t begin,size_t end,unsigned worker) {
  const DrawJob *job=context;
#if SMW_RENDER_PARALLEL && defined(__linux__)
  /* A late picture shows less than a late game or late sound. */
  static RENDER_LOCAL bool lowered;
  if(worker && !lowered) { lowered=true;setpriority(PRIO_PROCESS,(id_t)syscall(SYS_gettid),10); }
#else
  (void)worker;
#endif
  picture=job->picture;view=job->view;view_x=job->view_x;camera_behind=job->camera_behind;
  const int width=view.width, shift=background_shift();
  const uint8_t *stock=job->stock;
  const bool between=job->between, control=job->control;
  SlotList list;
  list_slots((int)begin,(int)end,between,&list);
  for(int y=(int)begin;y<(int)end;++y) {
    uint32_t *dst=(uint32_t *)(job->pixels+y*job->pitch);
    if(width!=job->surface_width) {
      memset(dst,0,job->surface_width*4);
      dst+=job->left;
    }
    const RasterLine *l=&lines[y];
    memcpy(&raster,l->regs,sizeof(l->regs));
    unsigned mode=raster.bgmode&7;
    if(between) for(int layer=0;layer<3;++layer) {
      raster.hScroll[layer]-=scroll_behind(y,0,layer);
      raster.vScroll[layer]-=scroll_behind(y,1,layer);
    }
    if(!job->composed || capture_failed || captured!=224 ||
       (mode!=1 && (mode!=7 || (raster.setini&0x40)))) {
      memset(dst,0,width*4);
      memcpy(dst+view_x,stock+y*256*4,256*4);
      continue;
    }
    if(raster.inidisp&128) { memset(dst,0,width*4); continue; }
    uint8_t brightness[32];
    for(int i=0;i<32;++i) brightness[i]=ppu_brightness_level(i,raster.inidisp&15);
    sprites(&raster,l,y,between,&list);
    if(mode==7) {
      /* The boss arena retains its native projection. Compose the exposed
       * margins from the same captured affine layer, objects and lava color
       * window instead of leaving a black 86-pixel strip at the right edge. */
      SnesMode7HdTransform transform=SnesMode7HdMakeTransform(raster.m7matrix,raster.m7sel,y+1);
      for(int sx=0;sx<width;++sx) {
        int x=sx-view_x;
        if(x>=0 && x<256) continue;
        unsigned pixel=SnesMode7HdSample(&transform,l->vram,x,0);
        uint16_t bg[3]={pixel?(uint16_t)(0x5000|pixel):0,0,0};
        dst[sx]=compose(&raster,l,brightness,bg,objects[sx],x);
      }
      memcpy(dst+view_x,stock+y*256*4,256*4);
      continue;
    }
    const unsigned enabled=raster.screenEnabled[0]|raster.screenEnabled[1];
    for(unsigned layer=0;layer<3;++layer) {
      if(enabled&(1u<<layer))
        background_row(&raster,l,layer,y+1,layer==1?shift:0,width,layer_rows[layer]);
      else memset(layer_rows[layer],0,width*sizeof(layer_rows[layer][0]));
    }
    compose_row(&raster,l,brightness,width,dst);
    if(control) for(int x=0;x<256;++x) {
      /* Compare the original projection to the native PPU as well. This
       * checks every native-area pixel without excusing a sky rectangle
       * that could also contain broken foreground, sprites or color math. */
      int sx=x+view_x;
      if(sx<0 || sx>=width) continue;
      if(!shift) { native_control[y*256+x]=dst[sx]; continue; }
      const uint16_t bg[3]={layer_rows[0][sx],background(&raster,l,1,x,y+1,0),layer_rows[2][sx]};
      native_control[y*256+x]=compose(&raster,l,brightness,bg,objects[sx],x);
    }
  }
}
static void draw_picture(Picture *source,uint8_t *pixels,size_t pitch,const uint8_t *stock,
                         bool between,bool control) {
  Picture *previous=picture;
  picture=source;
  DrawJob job={
    .picture=source,.pixels=pixels,.stock=stock,.pitch=pitch,
    .view=source->viewport,.view_x=native_x,.surface_width=source->viewport.width,
    .control=control,.between=between,
    .composed=source->viewport.width==256 && !SMW_RENDER_PARALLEL?between:level_scene,
  };
  if(between) {
    job.camera_behind=behind(newer->camera[0]-older->camera[0]);
    job.view_x-=behind(newer->offset-older->offset);
  }
#if SMW_RENDER_PARALLEL
  /* Other screens have nothing beyond the native picture. */
  if(!level_scene) {
    job.view=(SmwViewport){256,0,4.0/3};
    job.left=native_x;job.view_x=0;job.composed=true;
  }
  /* The threads sleep between pictures and live as long as the game. */
  static SnesRenderWorkers *workers;
  static bool started;
  /* The game thread draws now and then while a detached picture is drawn. */
  static pthread_mutex_t busy=PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&busy);
  if(!started) { started=true;workers=SnesRenderWorkersCreate(SMW_RENDER_THREADS); }
  SnesRenderWorkersRun(workers,224,8,draw_lines,&job);
  pthread_mutex_unlock(&busy);
#else
  draw_lines(&job,0,224,0);
#endif
  picture=previous;
}
#if SMW_RENDER_PARALLEL
static Picture *detached[SMW_RENDER_SLOTS];
#endif
void SmwRendererDraw(uint8_t *pixels,size_t pitch,const uint8_t *stock) {
  const char *directory=getenv("SMW_RENDER_DIAGNOSTICS");
  const bool control=directory && *directory;
  if(control) memcpy(native_control,stock,sizeof(native_control));
#if SMW_RENDER_PARALLEL
  if(taken>=0) { SmwRendererDrawDetached((unsigned)taken,pixels,pitch);return; }
#endif
  working.viewport=g_smw_viewport;
  draw_picture(&working,pixels,pitch,stock,prepare_between(),control);
}
#if SMW_RENDER_PARALLEL
bool SmwRendererDetach(unsigned slot,const uint8_t *stock) {
  /* Extra objects belong to the live PPU. */
  if(slot>=SMW_RENDER_SLOTS || taken>=0 || !g_smw_video.enabled || g_ppu->extraObjectCount) return false;
  Picture *to=detached[slot];
  if(!to) {
    to=calloc(1,sizeof(*to));
    RasterLine *rows=calloc(224,sizeof(*rows));
    uint32_t *pixels=malloc(256*224*4);
    if(!to || !rows || !pixels) { free(to);free(rows);free(pixels);return false; }
    to->own_lines=rows;to->stock=pixels;
    detached[slot]=to;
  }
  if(working.own_latched_draws.count>to->own_latched_draws.capacity) {
    SpriteDraw *items=realloc(to->own_latched_draws.items,working.own_latched_draws.count*sizeof(*items));
    if(!items) return false;
    to->own_latched_draws.items=items;to->own_latched_draws.capacity=working.own_latched_draws.count;
  }
  /* The next frame captures all its lines again, so those can change hands.
   * The game's own state goes on from here and must be copied. */
  RasterLine *rows=to->own_lines;to->own_lines=working.own_lines;working.own_lines=rows;
  SnesRasterSnapshotStore store=to->own_vram_snapshots;
  to->own_vram_snapshots=working.own_vram_snapshots;working.own_vram_snapshots=store;
  memcpy(to->own_obj_capture,working.own_obj_capture,sizeof(to->own_obj_capture));
  memcpy(to->own_bg3_capture,working.own_bg3_capture,sizeof(to->own_bg3_capture));
  memcpy(to->own_frame_ram,working.own_frame_ram,sizeof(to->own_frame_ram));
  memcpy(to->own_latched,working.own_latched,sizeof(to->own_latched));
  if(working.own_latched_draws.count)
    memcpy(to->own_latched_draws.items,working.own_latched_draws.items,
           working.own_latched_draws.count*sizeof(SpriteDraw));
  to->own_latched_draws.count=working.own_latched_draws.count;
  memcpy(to->own_draw_start,working.own_draw_start,sizeof(to->own_draw_start));
  to->own_captured=working.own_captured;to->own_native_x=working.own_native_x;
  to->own_capture_failed=working.own_capture_failed;to->own_level_scene=working.own_level_scene;
  to->viewport=g_smw_viewport;
  bool native=to->own_capture_failed || to->own_captured!=224;
  for(int y=0;y<224 && !native;++y)
    native=(to->own_lines[y].regs[offsetof(Ppu,bgmode)]&7)!=1;
  if(native) memcpy(to->stock,stock,256*224*4);
  taken=(int)slot;
  return true;
}
void SmwRendererDrawDetached(unsigned slot,uint8_t *pixels,size_t pitch) {
  Picture *from=slot<SMW_RENDER_SLOTS?detached[slot]:NULL;
  if(from) draw_picture(from,pixels,pitch,(const uint8_t *)from->stock,false,false);
}
#endif

/* A far object's wrapped native OAM can alias into the stock image, and a
 * piece whose OAM entry was reused is missing from it. Those footprints are
 * expected to differ. A piece still in OAM that lands wholly inside the native
 * view at other coordinates than its own is a defect, never an explanation. */
static bool outside_native(int x,int size) { return x<0 || x>256-size; }
static bool alias_footprint(int x,int y) {
  static const int sizes[8][2]={{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
  const RasterLine *l=&lines[y];
  for (size_t i=0;i<latched_draws.count;++i) {
    const SpriteDraw *d=&latched_draws.items[i];
    const OamOwner *o=&d->image;
    unsigned slot=d->slot;
    unsigned hi=(l->high[slot/4]>>((slot%4)*2))&3;
    bool matches=o->position==l->oam[slot*2] && o->attr==l->oam[slot*2+1] && d->high==hi;
    int old=(o->position&255)-((d->high&1)<<8);
    if (matches && old==o->x) continue;
    int size=sizes[l->regs[offsetof(Ppu,obsel)]>>5][(d->high>>1)&1];
    if (((y-(o->position>>8))&255)>=(unsigned)size) continue;
    if (matches && x>=old && x<old+size) return true;
    if ((!matches || outside_native(o->x,size)) && x>=o->x && x<o->x+size) return true;
  }
  for(unsigned slot=0;slot<128;++slot) {
    const OamOwner *o=&latched[slot];
    unsigned pos=l->oam[slot*2],attr=l->oam[slot*2+1];
    if(!o->valid || o->position!=pos || o->attr!=attr) continue;
    unsigned hi=l->high[slot/4]>>((slot%4)*2);
    int old=(pos&255)|((hi&1)<<8);
    if(old>=256)old-=512;
    if(old==o->x)continue;
    int size=sizes[l->regs[offsetof(Ppu,obsel)]>>5][(hi>>1)&1];
    if(((y-(pos>>8))&255)>=(unsigned)size)continue;
    if(x>=old && x<old+size)return true;
    if(outside_native(o->x,size) && x>=o->x && x<o->x+size)return true;
  }
  return false;
}
/* Opt-in capture and native-center oracle. Does not pause or modify the guest. */
void SmwRendererDiagnostics(const uint8_t *stock, const uint8_t *image, size_t pitch) {
  static unsigned frame;
  static FILE *trace;
  const char *directory=getenv("SMW_RENDER_DIAGNOSTICS");
  ++frame;
  if(!directory || !*directory) return;
  size_t size=(size_t)g_smw_viewport.width*224*4;
  unsigned differing=0, unexplained=0, parallax=0, active=0, far=0;
  /* Wide HUD anchoring is verified separately; its relocation is intentional. */
  for(int y=(g_smw_viewport.width==256?0:40);y<224;++y) for(int x=0;x<256;++x) {
    uint32_t a=((const uint32_t *)(image+y*pitch))[native_x+x];
    uint32_t b=((const uint32_t *)stock)[y*256+x];
    uint32_t c=native_control[y*256+x];
    if((a&0xffffff)!=(b&0xffffff)) ++differing;
    if((a&0xffffff)!=(c&0xffffff)) ++parallax;
    if((c&0xffffff)!=(b&0xffffff) && !alias_footprint(x,y)) ++unexplained;
  }
  int camera=read16(frame_ram,0x1a);
  for(int i=0;i<12;++i) if(frame_ram[0x14c8+i]) {
    ++active;
    int x=(frame_ram[0xe4+i]|(frame_ram[0x14e0+i]<<8))-camera;
    if(x<-64 || x>=320) ++far;
  }
  char path[1024];
  if(!trace) {
    snprintf(path,sizeof(path),"%s/frames.csv",directory);
    trace=fopen(path,"w");
    if(trace) fprintf(trace,"frame,mode,camera,width,active,far,native_differences,unexplained_differences,parallax_differences,simulation_camera,raster_camera,native_offset,vram_images,vram_copied_bytes,vram_capacity_bytes,vram_compared_bytes\n");
  }
  if(trace) {
    SmwRasterStats storage=SmwRendererGetRasterStats();
    fprintf(trace,"%u,%u,%d,%d,%u,%u,%u,%u,%u,%u,%u,%d,%u,%llu,%llu,%llu\n",frame,frame_ram[0x100],camera,
            g_smw_viewport.width,active,far,differing,unexplained,parallax,read16(g_ram,0x1a),
            read16(lines[80].regs,offsetof(Ppu,hScroll)),native_x,storage.vram_images,
            (unsigned long long)storage.vram_copied_bytes,(unsigned long long)storage.vram_capacity_bytes,
            (unsigned long long)storage.vram_compared_bytes);
    fflush(trace);
  }
  static FILE *sprite_trace;
  if(!sprite_trace) {
    snprintf(path,sizeof(path),"%s/sprites.csv",directory);
    sprite_trace=fopen(path,"w");
    if(sprite_trace) fprintf(sprite_trace,"frame,slot,status,id,record,x,y,load_flag,enter_timer,target,paused\n");
  }
  if(sprite_trace) {
    for(unsigned slot=0;slot<12;++slot) if(frame_ram[0x14c8+slot]) {
      unsigned record=frame_ram[0x161a+slot];
      fprintf(sprite_trace,"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",frame,slot,
              frame_ram[0x14c8+slot],frame_ram[0x9e + slot],record,
              frame_ram[0xe4+slot]|(frame_ram[0x14e0+slot]<<8),
              frame_ram[0xd8+slot]|(frame_ram[0x14d4+slot]<<8),
              record<128?frame_ram[0x1938+record]:0,frame_ram[0x1558+slot],
              frame_ram[0x1594+slot],frame_ram[0x13d4]);
    }
    fflush(sprite_trace);
  }
  const char *requested=getenv("SMW_RENDER_CAPTURE_FRAME");
  const char *interval=getenv("SMW_RENDER_CAPTURE_EVERY");
  unsigned every=interval && atoi(interval)>0?(unsigned)atoi(interval):300;
  bool selected=false;
  if(requested) {
    for(const char *cursor=requested;*cursor;) {
      char *end;
      unsigned long value=strtoul(cursor,&end,10);
      if(end==cursor) break;
      if(value==frame) selected=true;
      if(*end!=',') break;
      cursor=end+1;
    }
  } else selected=frame%every==0;
  if(!selected) return;
  snprintf(path,sizeof(path),"%s/frame-%06u.draws.json",directory,frame);
  FILE *draw_file=fopen(path,"w");
  if (draw_file) {
    fputs("[",draw_file);
    for (size_t i=0;i<latched_draws.count;++i) {
      const SpriteDraw *d=&latched_draws.items[i];
      fprintf(draw_file,"%s{\"slot\":%u,\"x\":%d,\"position\":%u,\"attr\":%u,\"high\":%u,\"kind\":%u,\"actor\":%u}",
              i?",":"",d->slot,d->image.x,d->image.position,d->image.attr,d->high,d->kind,d->actor);
    }
    fputs("]\n",draw_file);fclose(draw_file);
  }
  snprintf(path,sizeof(path),"%s/frame-%06u.bmp",directory,frame);
  FILE *f=fopen(path,"wb");
  if(!f) return;
  uint8_t header[54]={0x42,0x4d};
  uint32_t values[]={54+(uint32_t)size,54,40,(uint32_t)g_smw_viewport.width,224,0x200001};
  const unsigned offsets[]={2,10,14,18,22,26};
  for(unsigned i=0;i<6;++i) for(unsigned j=0;j<4;++j) header[offsets[i]+j]=(uint8_t)(values[i]>>(8*j));
  fwrite(header,1,54,f);
  for(int y=223;y>=0;--y) fwrite(image+(size_t)y*pitch,4,g_smw_viewport.width,f);
  fclose(f);
  if(requested && captured==224 && !capture_failed) {
    if(strchr(requested,',')) snprintf(path,sizeof(path),"%s/frame-%06u.swr",directory,frame);
    else snprintf(path,sizeof(path),"%s/frame.swr",directory);
    f=fopen(path,"wb");
    if(f) {
      fwrite(frame_ram,1,sizeof(frame_ram),f);
      /* One self-contained record per scanline, as tools/renderer_visibility.py
       * reads it: the shared VRAM image is written out, never its pointer. */
      for(int y=0;y<224;++y) {
        const RasterLine *l=&lines[y];
        fwrite(l->regs,1,sizeof(l->regs),f);
        fwrite(l->palette,1,sizeof(l->palette),f);
        fwrite(l->oam,1,sizeof(l->oam),f);
        fwrite(l->vram,2,0x8000,f);
        fwrite(l->high,1,sizeof(l->high),f);
      }
      fwrite(latched,1,sizeof(latched),f);
      fwrite(stock,1,256*224*4,f);
      fclose(f);
    }
  }
}
