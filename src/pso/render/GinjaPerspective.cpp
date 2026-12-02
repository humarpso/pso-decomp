#include <string.h>
#include "pso/render/GinjaView.h"
#include "types.h"
#include "pso/render/gjSystem.h"
#include "pso/system/NinjaTypes.h"

#include <stddef.h>
#include <math.h>
#include <dolphin/mtx.h>
#include <dolphin/gx/GXTransform.h>
#include <dolphin/gx/GXStruct.h>
#include "pso/camera/TCameraCtrl.h"
#include "pso/player/TObjPlayer.h"
#include "pso/math/AngleLookup.h"
#include "pso/math/AngleUnits.h"

SceneProjectionState scene_projection_state;

#pragma push
#pragma use_lmw_stmw off

#ifdef __PSP__
f32 psp_projection_widen = (480.0f / 272.0f) / (640.0f / 480.0f);
#endif

void set_perspective_projection_from_fov(s32 fov, f32 aspect, f32 near_z, f32 far_z) {
    s32 half;
    f32 c;
    f32 r;
    f32 width;
    f32 scale;
    f32 scale_y;
    f32 scale_x;
    f32 one;
#ifdef __PSP__
    // The 640x480 picture fills the PSP's 480x272 screen, wider by
    // psp_projection_widen than 4:3: the matrix gets that much more width at
    // the same vertical angle, so the scene is not stretched.
    f32 wide_aspect = aspect * psp_projection_widen;
    // The game sets the same projection before most draws: a call with the
    // inputs of the last one stores the outputs it computed (other code
    // writes some of them in between) without the trigonometry again.
    static struct {
        int valid;
        s32 fov;
        f32 aspect, wide_aspect, near_z, far_z, angle_scale, half_scale, screen_aspect, unit;
        u32 efb_height;
        Mtx44 matrix;
        f32 screen_scale, inv_screen_scale, width, scale_x, scale_y, inv_scale_x, inv_scale_y;
    } memo;
    if (memo.valid && memo.fov == fov && memo.aspect == aspect && memo.wide_aspect == wide_aspect && memo.near_z == near_z && memo.far_z == far_z &&
        memo.angle_scale == fov_angle_scale && memo.half_scale == screen_half_scale &&
        memo.screen_aspect == screen_aspect_ratio && memo.unit == projection_unit &&
        memo.efb_height == active_gx_render_mode->efbHeight) {
        memcpy(scene_projection_state.matrix, memo.matrix, sizeof(memo.matrix));
        GXSetProjection(scene_projection_state.matrix, GX_PERSPECTIVE);
        scene_projection_state.type = 0;
        scene_projection_state.near_z = near_z;
        scene_projection_state.far_z = far_z;
        scene_projection_state.aspect = aspect;
        scene_projection_state.screen_scale = memo.screen_scale;
        scene_projection_state.inv_screen_scale = memo.inv_screen_scale;
        screen_projection.distance = memo.screen_scale;
        screen_projection.width = memo.width;
        screen_projection.height = memo.unit;
        screen_projection.aspect = memo.unit / aspect;
        screen_projection.scale_x = memo.scale_x;
        screen_projection.scale_y = memo.scale_y;
        screen_projection.inv_scale_x = memo.inv_scale_x;
        screen_projection.inv_scale_y = memo.inv_scale_y;
        camera_clip_parameters[0] = far_z;
        camera_clip_parameters[1] = near_z;
        return;
    }
#endif
    half = (s32)((f32)fov * fov_angle_scale) / 2;
    c = cos_table_lookup(half);
    r = atan((sin_table_lookup(half) / c) / aspect);
#ifdef __PSP__
    C_MTXPerspective(scene_projection_state.matrix, angle_to_degrees * ((s32)(radians_to_angle * r) * 2), wide_aspect, near_z, far_z);
#else
    C_MTXPerspective(scene_projection_state.matrix, angle_to_degrees * ((s32)(radians_to_angle * r) * 2), aspect, near_z, far_z);
#endif
    GXSetProjection(scene_projection_state.matrix, GX_PERSPECTIVE);
    scene_projection_state.type = 0;
    scene_projection_state.near_z = near_z;
    scene_projection_state.far_z = far_z;
    scene_projection_state.aspect = aspect;
    scale = screen_half_scale * ((f32)active_gx_render_mode->efbHeight * scene_projection_state.matrix[1][1]);
    scene_projection_state.screen_scale = scale;
    one = projection_unit;
    scene_projection_state.inv_screen_scale = one / scale;
    screen_projection.distance = scale;
    width = aspect / screen_aspect_ratio;
    screen_projection.width = width;
    screen_projection.height = one;
    screen_projection.aspect = one / aspect;
    scale_x = width * (f32)(f64)screen_projection.distance;
    screen_projection.scale_x = scale_x;
    scale_y = -(one * (f32)(f64)screen_projection.distance);
    screen_projection.scale_y = scale_y;
    screen_projection.inv_scale_x = one / scale_x;
    screen_projection.inv_scale_y = one / (f32)(f64)scale_y;
    camera_clip_parameters[0] = far_z;
    camera_clip_parameters[1] = near_z;
#ifdef __PSP__
    memo.valid = 1;
    memo.fov = fov;
    memo.aspect = aspect;
    memo.wide_aspect = wide_aspect;
    memo.near_z = near_z;
    memo.far_z = far_z;
    memo.angle_scale = fov_angle_scale;
    memo.half_scale = screen_half_scale;
    memo.screen_aspect = screen_aspect_ratio;
    memo.unit = projection_unit;
    memo.efb_height = active_gx_render_mode->efbHeight;
    memcpy(memo.matrix, scene_projection_state.matrix, sizeof(memo.matrix));
    memo.screen_scale = scene_projection_state.screen_scale;
    memo.inv_screen_scale = scene_projection_state.inv_screen_scale;
    memo.width = screen_projection.width;
    memo.scale_x = screen_projection.scale_x;
    memo.scale_y = screen_projection.scale_y;
    memo.inv_scale_x = screen_projection.inv_scale_x;
    memo.inv_scale_y = screen_projection.inv_scale_y;
#endif
}
#pragma pop

__declspec(section ".sdata2") const f32 fov_angle_scale = 0.85f;
__declspec(section ".sdata2") const f64 angle_to_degrees = ANGLE_TO_DEGREES;
__declspec(section ".sdata2") const f64 radians_to_angle = RADIANS_TO_ANGLE;
__declspec(section ".sdata2") const f32 screen_half_scale = 0.5f;
__declspec(section ".sdata2") const f32 projection_unit = 1.0f;
__declspec(section ".sdata2") const f32 screen_aspect_ratio = 1.3333334f;
