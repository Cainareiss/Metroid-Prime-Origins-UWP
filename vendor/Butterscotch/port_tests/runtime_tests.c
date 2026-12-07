// SPDX-License-Identifier: GPL-3.0-or-later
#include "vm.h"
#include "vm_builtins.h"
#include "runner.h"
#include "instance.h"
#include "gml_array.h"
#include "gml_method.h"
#include "gl_common/gl_common.h"
#include "spatial_grid.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

void platformLog(const logType type, const char* format, va_list args) {
    (void)type;
    vfprintf(stderr, format, args);
}

static RValue call(VMContext* ctx, const char* name, RValue* args, int count) {
    BuiltinFunc builtin = VM_findBuiltin(ctx, name);
    CHECK(builtin != NULL);
    return builtin(ctx, args, count);
}

static void checkListValues(DsList* list, int32_t first, int32_t second) {
    CHECK(arrlen(list->items) == 2);
    CHECK(RValue_toInt32(list->items[0]) == first);
    CHECK(RValue_toInt32(list->items[1]) == second);
}

static int callbackCount;
static Instance* expectedBinding;
static int arrayForeachSeen;
static char stringForeachSeen[32];
static int stringForeachLength;

static uint32_t testSpriteGetTexture(MAYBE_UNUSED Renderer* renderer, int32_t tpagIndex) {
    return tpagIndex < 0 ? 0 : (uint32_t)tpagIndex + 1;
}

static RValue indexedValue(VMContext* ctx, RValue* args, int32_t count) {
    CHECK(count == 1);
    CHECK(ctx->currentInstance == expectedBinding);
    ++callbackCount;
    return RValue_makeInt32(RValue_toInt32(args[0]) + 10);
}

static RValue recordArrayItem(VMContext* ctx, RValue* args, int32_t count) {
    CHECK(count == 2);
    CHECK(ctx->currentInstance == expectedBinding);
    arrayForeachSeen = arrayForeachSeen * 10 + RValue_toInt32(args[1]);
    arrayForeachSeen = arrayForeachSeen * 10 + RValue_toInt32(args[0]);
    return RValue_makeUndefined();
}

static RValue mapArrayItem(VMContext* ctx, RValue* args, int32_t count) {
    CHECK(count == 2);
    CHECK(ctx->currentInstance == expectedBinding);
    return RValue_makeInt32(RValue_toInt32(args[0]) + RValue_toInt32(args[1]));
}

static RValue recordStringCharacter(VMContext* ctx, RValue* args, int32_t count) {
    CHECK(count == 2);
    CHECK(ctx->currentInstance == expectedBinding);
    CHECK(args[0].type == RVALUE_STRING && args[0].string != NULL);
    size_t charLength = strlen(args[0].string);
    CHECK(stringForeachLength + (int)charLength < (int)sizeof(stringForeachSeen));
    memcpy(stringForeachSeen + stringForeachLength, args[0].string, charLength);
    stringForeachLength += (int)charLength;
    stringForeachSeen[stringForeachLength] = '\0';
    arrayForeachSeen += RValue_toInt32(args[1]);
    return RValue_makeUndefined();
}

static void testStaticArrayWrites(void) {
    // Operand references are already resolved to VARI indices. Exercise the
    // actual POP/PUSH bytecode path, not just the public struct setters.
    uint32_t bytecode[] = {
        0x840F002A, 0x840FFFF0, 0x840F0000, // value 42, static, index 0
        0x45550000, 0,                     // pop.v.v array[0]
        0x840FFFF0, 0x840F0000,
        0xC0050000, 0,                     // push.v array[0]
        0x9C050000                          // ret.v
    };
    Variable variables[] = {
        {.name = "static_array", .instanceType = INSTANCE_STATIC, .varID = 10},
        // Struct fields may legally share names with instance built-ins.
        {.name = "x", .instanceType = INSTANCE_SELF, .varID = VARIABLE_BUILTIN}
    };
    CodeEntry code = {.name = "static_array_write_test", .length = sizeof(bytecode), .present = true};
    DataWin data = {0};
    data.detectedFormat.major = 2024;
    data.gen8.wadVersion = 17;
    data.bytecodeBuffer = (uint8_t*)bytecode;
    data.vari.variables = variables;
    data.vari.variableCount = 2;
    data.code.entries = &code;
    data.code.count = 1;
    Runner runner = {0};
    runner.dataWin = &data;
    VMContext* vm = VM_create(&data);
    vm->runner = &runner;
    runner.vmContext = vm;
    vm->globalScopeInstance = Instance_create(0, STRUCT_OBJECT_INDEX, 0, 0);
    vm->currentInstance = vm->globalScopeInstance;
    Instance* staticScope = VM_getOrCreateStaticStruct(vm, 0);

    for (int var = 0; var < 2; ++var) {
        for (int compound = 0; compound < 2; ++compound) {
            RValue shared = RValue_makeArray(GMLArray_create(&data, 1));
            VM_structSet(vm, staticScope, variables[var].name, shared, -1);
            bytecode[0] = compound ? 0x840FFFF0 : 0x840F002A;
            bytecode[1] = compound ? 0x840F0000 : 0x840FFFF0;
            bytecode[2] = compound ? 0x840F002A : 0x840F0000;
            bytecode[3] = compound ? 0x45520000 : 0x45550000;
            bytecode[4] = bytecode[8] = (uint32_t)var;
            RValue value = VM_executeCode(vm, 0);
            CHECK(RValue_toInt32(value) == 42);
            CHECK(RValue_toInt32(GMLArray_get(shared.array, 0)) == 42);
            CHECK(VM_structGetVariableByVarName(vm, vm->currentInstance,
                variables[var].name, -1).type == RVALUE_UNDEFINED);
            CHECK(vm->stack.top == 0);
            RValue_free(&value);
            RValue_free(&shared);
        }
    }
    VM_free(vm);
    for (int32_t i = 0; i < arrlen(runner.structInstances); ++i) {
        Instance_free(runner.structInstances[i]);
    }
    arrfree(runner.structInstances);
    hmfree(runner.instancesById);
}

static void testCollisionTargetArrays(void) {
    Sprite sprite = {.width = 16, .height = 16, .bboxMode = 1};
    GameObject objects[] = {{.parentId = -1}, {.parentId = -1}, {.parentId = 1}};
    DataWin data = {0};
    data.detectedFormat.major = 2024;
    data.sprt.sprites = &sprite;
    data.sprt.count = 1;
    data.objt.objects = objects;
    data.objt.count = 3;
    Runner runner = {0};
    runner.dataWin = &data;
    runner.spatialGrid = SpatialGrid_create(128, 128);
    runner.instancesByObject = calloc(3, sizeof(Instance**));
    runner.instancesByExactObject = calloc(3, sizeof(Instance**));
    Instance* caller = Instance_create(INSTANCE_ID_BASE, 0, 0, 0);
    Instance* wall = Instance_create(INSTANCE_ID_BASE + 1, 2, 32, 32);
    Instance* nearTarget = Instance_create(INSTANCE_ID_BASE + 2, 0, 100, 100);
    Instance* farTarget = Instance_create(INSTANCE_ID_BASE + 3, 1, 104, 100);
    caller->spriteIndex = wall->spriteIndex = 0;
    nearTarget->spriteIndex = farTarget->spriteIndex = 0;
    arrput(runner.instances, caller);
    arrput(runner.instances, wall);
    arrput(runner.instances, nearTarget);
    arrput(runner.instances, farTarget);
    hmput(runner.instancesById, caller->instanceId, caller);
    hmput(runner.instancesById, wall->instanceId, wall);
    hmput(runner.instancesById, nearTarget->instanceId, nearTarget);
    hmput(runner.instancesById, farTarget->instanceId, farTarget);
    Runner_addInstanceToObjectLists(&runner, caller);
    Runner_addInstanceToObjectLists(&runner, wall);
    Runner_addInstanceToObjectLists(&runner, nearTarget);
    Runner_addInstanceToObjectLists(&runner, farTarget);
    VMContext vm = {.runner = &runner, .dataWin = &data, .currentInstance = caller,
        .otherInstance = wall, .currentCodeName = "collision_array_test"};
    runner.vmContext = &vm;
    VMBuiltins_registerAll(&vm);

    RValue targets = RValue_makeArray(GMLArray_create(&data, 2));
    GMLArray_set(targets.array, 0, RValue_makeInt32(INSTANCE_NOONE));
    GMLArray_set(targets.array, 1, RValue_makeAssetRef(1, ASSET_TYPE_OBJECT));
    RValue at[] = {RValue_makeInt32(33), RValue_makeInt32(33), targets,
        RValue_makeBool(true), RValue_makeBool(true)};
    CHECK(RValue_toBool(call(&vm, "place_meeting", at, 3)));
    CHECK(RValue_toInt32(call(&vm, "instance_place", at, 3)) == (int32_t)wall->instanceId);
    CHECK(caller->x == 0 && caller->y == 0); // query must not move the player
    CHECK(RValue_toBool(call(&vm, "position_meeting", at, 3)));
    CHECK(RValue_toInt32(call(&vm, "instance_position", at, 3)) == (int32_t)wall->instanceId);
    CHECK(RValue_toInt32(call(&vm, "collision_point", at, 5)) == (int32_t)wall->instanceId);
    RValue box[] = {RValue_makeInt32(32), RValue_makeInt32(32), RValue_makeInt32(40),
        RValue_makeInt32(40), targets, RValue_makeBool(true), RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "collision_line", box, 7)) == (int32_t)wall->instanceId);
    CHECK(RValue_toInt32(call(&vm, "collision_rectangle", box, 7)) == (int32_t)wall->instanceId);
    CHECK(RValue_toInt32(call(&vm, "collision_ellipse", box, 7)) == (int32_t)wall->instanceId);
    RValue circle[] = {at[0], at[1], RValue_makeInt32(4), targets, at[3], at[4]};
    CHECK(RValue_toInt32(call(&vm, "collision_circle", circle, 6)) == (int32_t)wall->instanceId);
    // Instance IDs and other/self selectors also work inside arrays.
    GMLArray_set(targets.array, 1, RValue_makeInt32(wall->instanceId));
    CHECK(RValue_toBool(call(&vm, "place_meeting", at, 3)));
    RValue nestedTargets = RValue_makeArray(GMLArray_create(&data, 2));
    RValue nestedEmpty = RValue_makeArray(GMLArray_create(&data, 0));
    GMLArray_set(nestedTargets.array, 0, nestedEmpty);
    RValue_free(&nestedEmpty);
    GMLArray_set(nestedTargets.array, 1, RValue_makeAssetRef(1, ASSET_TYPE_OBJECT));
    RValue nestedQuery[] = {at[0], at[1], nestedTargets};
    CHECK(RValue_toBool(call(&vm, "place_meeting", nestedQuery, 3)));
    RValue_free(&nestedTargets);
    GMLArray_set(targets.array, 1, RValue_makeInt32(INSTANCE_OTHER));
    CHECK(RValue_toBool(call(&vm, "place_meeting", at, 3)));
    GMLArray_set(targets.array, 1, RValue_makeInt32(INSTANCE_SELF));
    at[0] = at[1] = RValue_makeInt32(0);
    CHECK(!RValue_toBool(call(&vm, "place_meeting", at, 3)));
    GMLArray_set(targets.array, 1, RValue_makeInt32(1));
    CHECK(!RValue_toBool(call(&vm, "place_meeting", at, 3)));
    CHECK(RValue_toInt32(call(&vm, "instance_place", at, 3)) == INSTANCE_NOONE);
    RValue empty = RValue_makeArray(GMLArray_create(&data, 0));
    at[2] = empty;
    CHECK(!RValue_toBool(call(&vm, "place_meeting", at, 3)));
    CHECK(RValue_toInt32(call(&vm, "instance_place", at, 3)) == INSTANCE_NOONE);
    CHECK(arrlen(runner.instanceSnapshots) == 0);

    // List collision APIs accept object arrays and return each instance once,
    // even when it matches both a parent and its child. Existing list contents
    // must stay at the front and must not affect the returned match count.
    RValue listTargets = RValue_makeArray(GMLArray_create(&data, 2));
    GMLArray_set(listTargets.array, 0, RValue_makeAssetRef(1, ASSET_TYPE_OBJECT));
    GMLArray_set(listTargets.array, 1, RValue_makeAssetRef(2, ASSET_TYPE_OBJECT));
    RValue orderedTargets = RValue_makeArray(GMLArray_create(&data, 2));
    GMLArray_set(orderedTargets.array, 0, RValue_makeAssetRef(0, ASSET_TYPE_OBJECT));
    GMLArray_set(orderedTargets.array, 1, RValue_makeAssetRef(1, ASSET_TYPE_OBJECT));
    arrput(runner.dsListPool, ((DsList){0}));
    DsList* results = &runner.dsListPool[0];
    arrput(results->items, RValue_makeReal(777.0));
    RValue listId = RValue_makeReal(0.0);

    RValue pointList[] = {RValue_makeReal(33), RValue_makeReal(33), listTargets,
        RValue_makeBool(true), RValue_makeBool(true), listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_point_list", pointList, 7)) == 1);
    CHECK(arrlen(results->items) == 2);
    CHECK(RValue_toInt32(results->items[0]) == 777);
    CHECK(RValue_toInt32(results->items[1]) == (int32_t)wall->instanceId);

    arrsetlen(results->items, 0);
    RValue lineList[] = {RValue_makeReal(32), RValue_makeReal(33), RValue_makeReal(47),
        RValue_makeReal(33), listTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_line_list", lineList, 9)) == 1);
    CHECK(arrlen(results->items) == 1);

    arrsetlen(results->items, 0);
    RValue rectList[] = {RValue_makeReal(32), RValue_makeReal(32), RValue_makeReal(40),
        RValue_makeReal(40), listTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_rectangle_list", rectList, 9)) == 1);
    CHECK(arrlen(results->items) == 1);

    arrsetlen(results->items, 0);
    RValue circleList[] = {RValue_makeReal(36), RValue_makeReal(36), RValue_makeReal(4),
        listTargets, RValue_makeBool(false), RValue_makeBool(true), listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_circle_list", circleList, 8)) == 1);
    CHECK(arrlen(results->items) == 1);

    arrsetlen(results->items, 0);
    RValue ellipseList[] = {RValue_makeReal(32), RValue_makeReal(32), RValue_makeReal(40),
        RValue_makeReal(40), listTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_ellipse_list", ellipseList, 9)) == 1);
    CHECK(arrlen(results->items) == 1);

    arrsetlen(results->items, 0);
    RValue placeList[] = {RValue_makeReal(33), RValue_makeReal(33), listTargets,
        listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "instance_place_list", placeList, 5)) == 1);
    CHECK(arrlen(results->items) == 1);
    CHECK(caller->x == 0 && caller->y == 0);

    arrsetlen(results->items, 0);
    RValue positionList[] = {RValue_makeReal(33), RValue_makeReal(33), listTargets,
        listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "instance_position_list", positionList, 5)) == 1);
    CHECK(arrlen(results->items) == 1);
    CHECK(RValue_toInt32(results->items[0]) == (int32_t)wall->instanceId);

    // `ordered=true` sorts only this query's appended IDs by distance to its
    // source point/shape. Arrays deliberately enumerate near first, while the
    // query center is closer to farTarget; array aggregation must sort globally.
    arrsetlen(results->items, 0);
    RValue orderedPoint[] = {RValue_makeReal(105), RValue_makeReal(101), orderedTargets,
        RValue_makeBool(false), RValue_makeBool(true), listId, RValue_makeBool(false)};
    CHECK(RValue_toInt32(call(&vm, "collision_point_list", orderedPoint, 7)) == 2);
    checkListValues(results, (int32_t)nearTarget->instanceId, (int32_t)farTarget->instanceId);
    arrsetlen(results->items, 0);
    orderedPoint[6] = RValue_makeBool(true);
    CHECK(RValue_toInt32(call(&vm, "collision_point_list", orderedPoint, 7)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);

    arrsetlen(results->items, 0);
    RValue orderedLine[] = {RValue_makeReal(90), RValue_makeReal(100), RValue_makeReal(120),
        RValue_makeReal(100), orderedTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "collision_line_list", orderedLine, 9)) == 2);
    checkListValues(results, (int32_t)nearTarget->instanceId, (int32_t)farTarget->instanceId);

    arrsetlen(results->items, 0);
    RValue orderedRectangle[] = {RValue_makeReal(90), RValue_makeReal(90), RValue_makeReal(120),
        RValue_makeReal(110), orderedTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "collision_rectangle_list", orderedRectangle, 9)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);

    arrsetlen(results->items, 0);
    RValue orderedCircle[] = {RValue_makeReal(103), RValue_makeReal(100), RValue_makeReal(10),
        orderedTargets, RValue_makeBool(false), RValue_makeBool(true), listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "collision_circle_list", orderedCircle, 8)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);

    arrsetlen(results->items, 0);
    RValue orderedEllipse[] = {RValue_makeReal(90), RValue_makeReal(90), RValue_makeReal(120),
        RValue_makeReal(110), orderedTargets, RValue_makeBool(false), RValue_makeBool(true),
        listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "collision_ellipse_list", orderedEllipse, 9)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);

    caller->x = 98;
    caller->y = 100;
    arrsetlen(results->items, 0);
    RValue orderedPlace[] = {RValue_makeReal(106), RValue_makeReal(100), orderedTargets,
        listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "instance_place_list", orderedPlace, 5)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);
    CHECK(caller->x == 98 && caller->y == 100);
    caller->x = caller->y = 0;

    arrsetlen(results->items, 0);
    RValue orderedPosition[] = {RValue_makeReal(105), RValue_makeReal(101), orderedTargets,
        listId, RValue_makeBool(true)};
    CHECK(RValue_toInt32(call(&vm, "instance_position_list", orderedPosition, 5)) == 2);
    checkListValues(results, (int32_t)farTarget->instanceId, (int32_t)nearTarget->instanceId);

    RValue_free(&empty);
    RValue_free(&listTargets);
    RValue_free(&orderedTargets);
    RValue_free(&targets);
    arrfree(results->items);
    arrfree(runner.dsListPool);
    SpatialGrid_free(runner.spatialGrid);
    for (int i = 0; i < 3; ++i) {
        arrfree(runner.instancesByObject[i]);
        arrfree(runner.instancesByExactObject[i]);
    }
    free(runner.instancesByObject);
    free(runner.instancesByExactObject);
    arrfree(runner.instances);
    arrfree(runner.instanceSnapshots);
    hmfree(runner.instancesById);
    Instance_free(caller);
    Instance_free(wall);
    Instance_free(nearTarget);
    Instance_free(farTarget);
    shfree(vm.builtinMap);
}

int main(void) {
    testStaticArrayWrites();
    testCollisionTargetArrays();
    // gpu_get_blendmode_ext exposes GameMaker factors, not OpenGL enums.
    CHECK(GLCommon_blendModeToSFactor(bm_normal) == bm_src_alpha);
    CHECK(GLCommon_blendModeToDFactor(bm_normal) == bm_inv_src_alpha);
    CHECK(GLCommon_blendFactorToGL(GLCommon_blendModeToSFactor(bm_normal)) == GL_SRC_ALPHA);
    CHECK(GLCommon_blendFactorToGL(GLCommon_blendModeToDFactor(bm_normal)) == GL_ONE_MINUS_SRC_ALPHA);
    CHECK(GLCommon_blendModeToSFactor(bm_add) == bm_src_alpha);
    CHECK(GLCommon_blendModeToDFactor(bm_add) == bm_one);
    CHECK(GLCommon_blendModeToSFactor(bm_subtract) == bm_zero);
    CHECK(GLCommon_blendModeToDFactor(bm_subtract) == bm_inv_src_color);
    DataWin data = {0};
    data.detectedFormat.major = 2024;
    Runner runner = {0};
    runner.dataWin = &data;
    runner.mathEpsilon = GML_MATH_EPSILON;
    VMContext vm = {0};
    vm.dataWin = &data;
    vm.runner = &runner;
    vm.currentCodeName = "runtime_regression_tests";
    vm.globalScopeInstance = Instance_create(0, STRUCT_OBJECT_INDEX, 0, 0);
    vm.currentInstance = vm.globalScopeInstance;
    VMBuiltins_registerAll(&vm);
    RValue result;

    runner.osType = OS_UWP;
    CHECK(RValue_toBool(call(&vm, "window_get_fullscreen", NULL, 0)));
    CHECK(!RValue_toBool(call(&vm, "os_is_paused", NULL, 0)));
    result = call(&vm, "window_center", NULL, 0);
    CHECK(result.type == RVALUE_UNDEFINED);
    RValue_free(&result);

    RValue builtinFunctionReference = VMBuiltins_getVariable(&vm, vm.globalScopeInstance,
        BUILTIN_VAR_UNKNOWN, "gamepad_set_vibration", -1);
    CHECK(builtinFunctionReference.type == RVALUE_METHOD);
    CHECK(builtinFunctionReference.method != NULL && builtinFunctionReference.method->builtin == VM_findBuiltin(&vm, "gamepad_set_vibration"));
    RValue_free(&builtinFunctionReference);

    int16_t pointerNullId = VMBuiltins_resolveBuiltinVarId("pointer_null");
    CHECK(pointerNullId != BUILTIN_VAR_UNKNOWN);
    result = VMBuiltins_getVariable(&vm, vm.globalScopeInstance, pointerNullId, "pointer_null", -1);
    CHECK(result.type == RVALUE_REAL && result.real == 0.0);
    RValue_free(&result);

    Font* fontEntries = calloc(3, sizeof(Font));
    CHECK(fontEntries != NULL);
    fontEntries[0].present = true;
    fontEntries[0].name = "scribble_fallback_font";
    fontEntries[1].present = false;
    FontGlyph spriteFontGlyph = {0};
    spriteFontGlyph.character = 'A';
    spriteFontGlyph.spriteFrameIndex = 4;
    fontEntries[2].name = "runtime_sprite_font";
    fontEntries[2].tpagIndex = -1;
    fontEntries[2].isSpriteFont = true;
    fontEntries[2].spriteIndex = 7;
    fontEntries[2].glyphCount = 1;
    fontEntries[2].glyphs = &spriteFontGlyph;
    data.font.fonts = fontEntries;
    data.font.count = 3;
    int32_t spriteFrameTpagIndices[] = {0, 1};
    Sprite runtimeSprite = {
        .width = 10,
        .height = 12,
        .textureCount = 2,
        .tpagIndices = spriteFrameTpagIndices
    };
    data.sprt.sprites = &runtimeSprite;
    data.sprt.count = 1;
    TexturePageItem spriteFrameTpag[] = {
        {.sourceWidth = 8, .sourceHeight = 12, .boundingWidth = 10, .boundingHeight = 12},
        {.sourceWidth = 6, .sourceHeight = 12, .boundingWidth = 10, .boundingHeight = 12}
    };
    data.tpag.items = spriteFrameTpag;
    data.tpag.count = 2;
    RendererVtable testRendererVtable = {.spriteGetTexture = testSpriteGetTexture};
    Renderer testRenderer = {.vtable = &testRendererVtable, .dataWin = &data};
    runner.renderer = &testRenderer;
    const char* fontInfoNames[] = {
        "spriteIndex", "size", "ascender", "ascenderOffset", "sdfSpread",
        "sdfEnabled", "freetype", "name", "bold", "italic", "texture",
        "glyphs", "A", "B", " ", "char", "x", "y", "frames", "w", "h",
        "x_offset", "y_offset", "original_width", "original_height",
        "crop_width", "crop_height", "width", "height", "xoffset", "yoffset",
        "transparent", "smooth", "type", "bbox_left", "bbox_top", "bbox_right",
        "bbox_bottom", "num_subimages", "use_mask", "num_masks", "rotated_bounds",
        "nineslice", "messages", "frame_info", "frame_speed", "frame_type"
    };
    for (int32_t i = 0; i < (int32_t)(sizeof(fontInfoNames) / sizeof(fontInfoNames[0])); ++i) {
        shput(vm.varNameMap, (char*)fontInfoNames[i], 1000 + i);
    }

    // Scribble reads sprite_get_info().frames[].texture and passes that value
    // to texture_get_texel_width()/texture_set_stage(). It must match the
    // engine's sprite_get_texture() handle, not expose the zero-based TPAG id.
    RValue spriteInfoArgs[] = {RValue_makeInt32(0)};
    result = call(&vm, "sprite_get_info", spriteInfoArgs, 1);
    RValue frames = VM_structGetVariableByVarName(&vm, result.structInst, "frames", -1);
    CHECK(frames.type == RVALUE_ARRAY && GMLArray_length1D(frames.array) == 2);
    RValue frame0 = GMLArray_get(frames.array, 0);
    RValue frame1 = GMLArray_get(frames.array, 1);
    RValue frame0Texture = VM_structGetVariableByVarName(&vm, frame0.structInst, "texture", -1);
    RValue frame1Texture = VM_structGetVariableByVarName(&vm, frame1.structInst, "texture", -1);
    RValue spriteTextureArgs[] = {RValue_makeInt32(0), RValue_makeInt32(0)};
    RValue spriteTexture = call(&vm, "sprite_get_texture", spriteTextureArgs, 2);
    CHECK(RValue_toInt32(frame0Texture) == RValue_toInt32(spriteTexture));
    CHECK(RValue_toInt32(frame0Texture) == 1 && RValue_toInt32(frame1Texture) == 2);
    RValue_free(&spriteTexture);
    RValue_free(&frame0Texture);
    RValue_free(&frame1Texture);
    RValue_free(&frame0);
    RValue_free(&frame1);
    RValue_free(&result);

    Sound soundEntries[1] = {0};
    soundEntries[0].present = true;
    soundEntries[0].name = "snd_scribble_click";
    data.sond.sounds = soundEntries;
    data.sond.count = 1;
    RValue fontType[] = {RValue_makeInt32(ASSET_TYPE_FONT)};
    result = call(&vm, "asset_get_ids", fontType, 1);
    CHECK(result.type == RVALUE_ARRAY && GMLArray_length1D(result.array) == 1);
    RValue fontRef = GMLArray_get(result.array, 0);
    CHECK(fontRef.type == RVALUE_ASSETREF && fontRef.assetRefType == ASSET_TYPE_FONT && fontRef.int32 == 0);
    RValue_free(&result);

    RValue handleArgs[] = {RValue_makeString("ref font scribble_fallback_font")};
    result = call(&vm, "handle_parse", handleArgs, 1);
    CHECK(result.type == RVALUE_ASSETREF && result.assetRefType == ASSET_TYPE_FONT && result.int32 == 0);
    RValue_free(&result);

    RValue typeArgs[] = {RValue_makeString("scribble_fallback_font")};
    CHECK(RValue_toInt32(call(&vm, "asset_get_type", typeArgs, 1)) == ASSET_TYPE_FONT);
    typeArgs[0] = RValue_makeString("snd_scribble_click");
    CHECK(RValue_toInt32(call(&vm, "asset_get_type", typeArgs, 1)) == ASSET_TYPE_SOUND);
    typeArgs[0] = RValue_makeString("not_an_asset");
    CHECK(RValue_toInt32(call(&vm, "asset_get_type", typeArgs, 1)) == -1);
    typeArgs[0] = RValue_makeAssetRef(0, ASSET_TYPE_FONT);
    CHECK(RValue_toInt32(call(&vm, "asset_get_type", typeArgs, 1)) == ASSET_TYPE_FONT);

    // Sprite-font metadata keeps the Unicode map key but exposes the sprite
    // frame index in `char`, matching GameMaker's font_get_info contract.
    RValue spriteFontInfoArg[] = {RValue_makeInt32(2)};
    result = call(&vm, "font_get_info", spriteFontInfoArg, 1);
    CHECK(result.type == RVALUE_STRUCT);
    RValue glyphMap = VM_structGetVariableByVarName(&vm, result.structInst, "glyphs", -1);
    CHECK(glyphMap.type == RVALUE_STRUCT);
    RValue glyphA = VM_structGetVariableByVarName(&vm, glyphMap.structInst, "A", -1);
    CHECK(glyphA.type == RVALUE_STRUCT);
    RValue frameIndex = VM_structGetVariableByVarName(&vm, glyphA.structInst, "char", -1);
    CHECK(RValue_toInt32(frameIndex) == 4);
    CHECK(VM_structGetVariableByVarName(&vm, glyphA.structInst, "x", -1).type == RVALUE_UNDEFINED);
    RValue_free(&result);

    // font_add_sprite creates a runtime Font without a parsed FONT-chunk
    // record. It must be fully initialized, exist to font_exists(), and must
    // never inherit SDF metadata from whatever followed the previous allocation.
    RValue addSpriteFontArgs[] = {
        RValue_makeInt32(0), RValue_makeInt32('A'), RValue_makeBool(true), RValue_makeInt32(1)
    };
    result = call(&vm, "font_add_sprite", addSpriteFontArgs, 4);
    CHECK(result.type == RVALUE_REAL && RValue_toInt32(result) == 3);
    RValue_free(&result);
    RValue runtimeFontExistsArgs[] = {RValue_makeInt32(3)};
    CHECK(RValue_toBool(call(&vm, "font_exists", runtimeFontExistsArgs, 1)));
    result = call(&vm, "font_get_info", runtimeFontExistsArgs, 1);
    CHECK(result.type == RVALUE_STRUCT);
    RValue sdfEnabled = VM_structGetVariableByVarName(&vm, result.structInst, "sdfEnabled", -1);
    RValue sdfSpread = VM_structGetVariableByVarName(&vm, result.structInst, "sdfSpread", -1);
    RValue ascender = VM_structGetVariableByVarName(&vm, result.structInst, "ascender", -1);
    CHECK(sdfEnabled.type == RVALUE_BOOL && !RValue_toBool(sdfEnabled));
    CHECK(RValue_toInt32(sdfSpread) == 0 && RValue_toInt32(ascender) == 0);
    RValue_free(&result);

    RValue joinArgs[] = {RValue_makeString("/"), RValue_makeString("ui"), RValue_makeInt32(7), RValue_makeString("start")};
    result = call(&vm, "string_join", joinArgs, 4);
    CHECK(result.type == RVALUE_STRING && strcmp(result.string, "ui/7/start") == 0);
    RValue_free(&result);

    RValue concatValues = RValue_makeArray(GMLArray_create(&data, 3));
    GMLArray_set(concatValues.array, 0, RValue_makeString("a"));
    GMLArray_set(concatValues.array, 1, RValue_makeInt32(17));
    GMLArray_set(concatValues.array, 2, RValue_makeString("c"));
    RValue concatArgs[] = {concatValues, RValue_makeInt32(-1), RValue_makeInt32(-3)};
    result = call(&vm, "string_concat_ext", concatArgs, 3);
    CHECK(result.type == RVALUE_STRING && strcmp(result.string, "c17a") == 0);
    RValue_free(&result);

    RValue stringCallback = RValue_makeMethod(GMLMethod_createBuiltin(recordStringCharacter, vm.globalScopeInstance->instanceId, vm.globalScopeInstance));
    expectedBinding = vm.globalScopeInstance;
    arrayForeachSeen = 0;
    stringForeachLength = 0;
    RValue stringForeachArgs[] = {RValue_makeString("A\xC3\xA9" "C"), stringCallback, RValue_makeInt32(-1), RValue_makeInt32(-2)};
    result = call(&vm, "string_foreach", stringForeachArgs, 4);
    CHECK(result.type == RVALUE_UNDEFINED);
    CHECK(strcmp(stringForeachSeen, "C\xC3\xA9") == 0 && arrayForeachSeen == 5);
    RValue_free(&result);

    // buffer_poke must encode at its requested byte offset without moving the cursor.
    RValue bufferCreateArgs[] = {RValue_makeInt32(8), RValue_makeInt32(GML_BUFFER_FIXED), RValue_makeInt32(1)};
    int32_t bufferId = RValue_toInt32(call(&vm, "buffer_create", bufferCreateArgs, 3));
    RValue seekArgs[] = {RValue_makeInt32(bufferId), RValue_makeInt32(GML_BUFFER_SEEK_START), RValue_makeInt32(6)};
    call(&vm, "buffer_seek", seekArgs, 3);
    RValue pokeArgs[] = {RValue_makeInt32(bufferId), RValue_makeInt32(2), RValue_makeInt32(GML_BUFTYPE_U32), RValue_makeInt32(0x12345678)};
    call(&vm, "buffer_poke", pokeArgs, 4);
    RValue tellArgs[] = {RValue_makeInt32(bufferId)};
    CHECK(RValue_toInt32(call(&vm, "buffer_tell", tellArgs, 1)) == 6);
    GmlBuffer* testBuffer = &runner.gmlBufferPool[bufferId];
    CHECK(testBuffer->data[2] == 0x78 && testBuffer->data[3] == 0x56 &&
          testBuffer->data[4] == 0x34 && testBuffer->data[5] == 0x12);
    RValue growArgs[] = {RValue_makeInt32(2), RValue_makeInt32(GML_BUFFER_GROW), RValue_makeInt32(1)};
    int32_t growId = RValue_toInt32(call(&vm, "buffer_create", growArgs, 3));
    RValue growPokeArgs[] = {RValue_makeInt32(growId), RValue_makeInt32(3), RValue_makeInt32(GML_BUFTYPE_U8), RValue_makeInt32(0xA5)};
    call(&vm, "buffer_poke", growPokeArgs, 4);
    GmlBuffer* growBuffer = &runner.gmlBufferPool[growId];
    CHECK(growBuffer->size >= 4 && growBuffer->usedSize == 4 && growBuffer->data[3] == 0xA5);

    // Reproduce Input 10's global initialization guard, not just a plain struct.
    shput(vm.varNameMap, "__inputPlugInGuard", 123);
    shput(vm.varNameMap, "keep", 124);
    Instance_setSelfVar(vm.globalScopeInstance, 123, RValue_makeBool(true));
    Instance_setSelfVar(vm.globalScopeInstance, 124, RValue_makeInt32(7));
    RValue removeArgs[] = {RValue_makeInt32(INSTANCE_GLOBAL), RValue_makeString("__inputPlugInGuard")};
    result = call(&vm, "struct_remove", removeArgs, 2);
    RValue_free(&result);
    CHECK(!IntRValueHashMap_contains(&vm.globalScopeInstance->selfVars, 123));
    CHECK(RValue_toInt32(Instance_getSelfVar(vm.globalScopeInstance, 124)) == 7);
    result = call(&vm, "struct_remove", removeArgs, 2);
    RValue_free(&result);
    CHECK(!IntRValueHashMap_contains(&vm.globalScopeInstance->selfVars, 123));

    Instance* binding = Instance_create(INSTANCE_ID_BASE + 1, STRUCT_OBJECT_INDEX, 0, 0);
    binding->refCount = 1;
    removeArgs[0] = RValue_makeStructWeak(binding);
    removeArgs[1] = RValue_makeString("keep");
    Instance_setSelfVar(binding, 124, RValue_makeInt32(8));
    result = call(&vm, "struct_remove", removeArgs, 2);
    RValue_free(&result);
    CHECK(!IntRValueHashMap_contains(&binding->selfVars, 124));

    RValue values = RValue_makeArray(GMLArray_create(&data, 3));
    GMLArray_set(values.array, 0, RValue_makeString("first"));
    GMLArray_set(values.array, 1, RValue_makeReal(42));
    GMLArray_set(values.array, 2, RValue_makeString("first"));
    RValue findArgs[] = {values, RValue_makeString("first"), RValue_makeInt32(0), RValue_makeInt32(3)};
    CHECK(RValue_toInt32(call(&vm, "array_get_index", findArgs, 2)) == 0);
    findArgs[2] = RValue_makeInt32(-1);
    findArgs[3] = RValue_makeInt32(-3);
    CHECK(RValue_toInt32(call(&vm, "array_get_index", findArgs, 4)) == 2);
    findArgs[1] = RValue_makeInt32(42);
    CHECK(RValue_toInt32(call(&vm, "array_get_index", findArgs, 4)) == 1);
    findArgs[3] = RValue_makeInt32(-1);
    CHECK(RValue_toInt32(call(&vm, "array_get_index", findArgs, 4)) == -1);
    RValue empty = RValue_makeArray(GMLArray_create(&data, 0));
    findArgs[0] = empty;
    CHECK(RValue_toInt32(call(&vm, "array_get_index", findArgs, 2)) == -1);

    // Test callback binding and restoration. The struct is deliberately NOT in
    // instancesById: script_execute must honor the retained boundStruct pointer.
    expectedBinding = binding;
    RValue callback = RValue_makeMethod(GMLMethod_createBuiltin(indexedValue, binding->instanceId, binding));
    RValue createArgs[] = {RValue_makeInt32(3), callback};
    result = call(&vm, "array_create_ext", createArgs, 2);
    CHECK(result.type == RVALUE_ARRAY && GMLArray_length1D(result.array) == 3);
    CHECK(callbackCount == 3);
    CHECK(RValue_toInt32(GMLArray_get(result.array, 0)) == 10);
    CHECK(RValue_toInt32(GMLArray_get(result.array, 2)) == 12);
    CHECK(vm.currentInstance == vm.globalScopeInstance);
    RValue_free(&result);
    createArgs[0] = RValue_makeInt32(0);
    result = call(&vm, "array_create_ext", createArgs, 2);
    CHECK(result.type == RVALUE_ARRAY && GMLArray_length1D(result.array) == 0);
    CHECK(callbackCount == 3);
    RValue_free(&result);
    createArgs[0] = RValue_makeInt32(-1);
    result = call(&vm, "array_create_ext", createArgs, 2);
    CHECK(result.type == RVALUE_UNDEFINED);
    RValue_free(&result);

    RValue numbers = RValue_makeArray(GMLArray_create(&data, 3));
    GMLArray_set(numbers.array, 0, RValue_makeInt32(5));
    GMLArray_set(numbers.array, 1, RValue_makeInt32(6));
    GMLArray_set(numbers.array, 2, RValue_makeInt32(7));
    RValue foreachCallback = RValue_makeMethod(GMLMethod_createBuiltin(recordArrayItem, binding->instanceId, binding));
    arrayForeachSeen = 0;
    RValue foreachArgs[] = {numbers, foreachCallback, RValue_makeInt32(-1), RValue_makeInt32(-2)};
    result = call(&vm, "array_foreach", foreachArgs, 4);
    CHECK(result.type == RVALUE_UNDEFINED && arrayForeachSeen == 2716);
    RValue_free(&result);

    RValue mappedNumbers = RValue_makeArray(GMLArray_create(&data, 3));
    GMLArray_set(mappedNumbers.array, 0, RValue_makeInt32(5));
    GMLArray_set(mappedNumbers.array, 1, RValue_makeInt32(6));
    GMLArray_set(mappedNumbers.array, 2, RValue_makeInt32(7));
    RValue mapper = RValue_makeMethod(GMLMethod_createBuiltin(mapArrayItem, binding->instanceId, binding));
    RValue mapArgs[] = {mappedNumbers, mapper};
    result = call(&vm, "array_map_ext", mapArgs, 2);
    CHECK(RValue_toInt32(result) == 3);
    CHECK(RValue_toInt32(GMLArray_get(numbers.array, 0)) == 5);
    CHECK(RValue_toInt32(GMLArray_get(mappedNumbers.array, 0)) == 5);
    CHECK(RValue_toInt32(GMLArray_get(mappedNumbers.array, 1)) == 7);
    CHECK(RValue_toInt32(GMLArray_get(mappedNumbers.array, 2)) == 9);
    RValue_free(&result);

    RValue methodCallArray = RValue_makeArray(GMLArray_create(&data, 3));
    GMLArray_set(methodCallArray.array, 0, RValue_makeInt32(2));
    GMLArray_set(methodCallArray.array, 1, RValue_makeInt32(12));
    GMLArray_set(methodCallArray.array, 2, RValue_makeInt32(22));
    callbackCount = 0;
    RValue methodCallArgs[] = {callback, methodCallArray, RValue_makeInt32(1), RValue_makeInt32(1)};
    result = call(&vm, "method_call", methodCallArgs, 4);
    CHECK(RValue_toInt32(result) == 22 && callbackCount == 1);
    CHECK(vm.currentInstance == vm.globalScopeInstance);
    RValue_free(&result);

    RValue pointerArgs[] = {RValue_makeInt32(0x1234)};
    result = call(&vm, "ptr", pointerArgs, 1);
    CHECK(RValue_toInt32(result) == 0x1234);
    RValue_free(&result);

    result = call(&vm, "os_get_info", NULL, 0);
    CHECK(result.type == RVALUE_REAL);
    RValue osMapId = RValue_makeInt32(RValue_toInt32(result));
    RValue osPlatformArgs[] = {osMapId, RValue_makeString("platform")};
    RValue osPlatform = call(&vm, "ds_map_find_value", osPlatformArgs, 2);
    CHECK(osPlatform.type == RVALUE_STRING && strcmp(osPlatform.string, "UWP") == 0);
    RValue_free(&osPlatform);
    RValue os64Args[] = {osMapId, RValue_makeString("is64bit")};
    RValue os64 = call(&vm, "ds_map_find_value", os64Args, 2);
    CHECK(RValue_toBool(os64) == (sizeof(void*) == 8));
    RValue_free(&os64);
    call(&vm, "ds_map_destroy", &osMapId, 1);

    runner.mouse = RunnerMouse_create();
    RunnerMouse_onButtonDown(runner.mouse, GML_MB_LEFT);
    RValue mouseEdgeArgs[] = {RValue_makeInt32(0), RValue_makeInt32(GML_MB_LEFT)};
    CHECK(RValue_toBool(call(&vm, "device_mouse_check_button_pressed", mouseEdgeArgs, 2)));
    RunnerMouse_beginFrame(runner.mouse);
    RunnerMouse_onButtonUp(runner.mouse, GML_MB_LEFT);
    CHECK(RValue_toBool(call(&vm, "device_mouse_check_button_released", mouseEdgeArgs, 2)));
    RValue vibrationArgs[] = {RValue_makeInt32(0), RValue_makeReal(0.5), RValue_makeReal(1.0)};
    result = call(&vm, "gamepad_set_vibration", vibrationArgs, 3);
    CHECK(result.type == RVALUE_UNDEFINED);
    RValue_free(&result);

    RValue shuffleArgs[] = {numbers, RValue_makeInt32(2), RValue_makeInt32(-2)};
    result = call(&vm, "array_shuffle", shuffleArgs, 3);
    CHECK(result.type == RVALUE_ARRAY && result.array != numbers.array && GMLArray_length1D(result.array) == 2);
    int shuffledTotal = RValue_toInt32(GMLArray_get(result.array, 0)) + RValue_toInt32(GMLArray_get(result.array, 1));
    CHECK(shuffledTotal == 13);
    CHECK(RValue_toInt32(GMLArray_get(numbers.array, 0)) == 5 && RValue_toInt32(GMLArray_get(numbers.array, 2)) == 7);
    RValue_free(&result);

    // variable_clone must copy nested arrays/structs, preserve aliases/cycles,
    // and rebind methods whose self belongs to the cloned graph.
    Instance* cloneSource = Runner_createStruct(&runner);
    Instance* cloneChild = Runner_createStruct(&runner);
    Instance_setSelfVar(cloneChild, 501, RValue_makeInt32(9));
    Instance_setSelfVar(cloneChild, 502, RValue_makeStructWeak(cloneSource));
    Instance_setSelfVar(cloneSource, 500, RValue_makeStructWeak(cloneChild));
    RValue childArray = RValue_makeArray(GMLArray_create(&data, 1));
    GMLArray_set(childArray.array, 0, RValue_makeStructWeak(cloneChild));
    Instance_setSelfVar(cloneSource, 503, childArray);
    RValue_free(&childArray);
    RValue cloneMethod = RValue_makeMethod(GMLMethod_createBuiltin(indexedValue, cloneSource->instanceId, cloneSource));
    Instance_setSelfVar(cloneSource, 504, cloneMethod);
    RValue_free(&cloneMethod);
    RValue cloneArgs[] = {RValue_makeStructWeak(cloneSource), RValue_makeInt32(8)};
    result = call(&vm, "variable_clone", cloneArgs, 2);
    CHECK(result.type == RVALUE_STRUCT && result.structInst != cloneSource);
    RValue clonedChildValue = VM_structGetVariableByVarId(result.structInst, 500, -1);
    CHECK(clonedChildValue.type == RVALUE_STRUCT && clonedChildValue.structInst != cloneChild);
    CHECK(RValue_toInt32(VM_structGetVariableByVarId(clonedChildValue.structInst, 501, -1)) == 9);
    RValue childBackRef = VM_structGetVariableByVarId(clonedChildValue.structInst, 502, -1);
    CHECK(childBackRef.type == RVALUE_STRUCT && childBackRef.structInst == result.structInst);
    RValue clonedArray = VM_structGetVariableByVarId(result.structInst, 503, -1);
    CHECK(clonedArray.type == RVALUE_ARRAY && clonedArray.array != Instance_getSelfVar(cloneSource, 503).array);
    RValue clonedArrayChild = GMLArray_get(clonedArray.array, 0);
    CHECK(clonedArrayChild.type == RVALUE_STRUCT && clonedArrayChild.structInst == clonedChildValue.structInst);
    RValue clonedMethod = VM_structGetVariableByVarId(result.structInst, 504, -1);
    CHECK(clonedMethod.type == RVALUE_METHOD && clonedMethod.method->boundStruct == result.structInst);
    RValue_free(&result);
    RValue shallowArgs[] = {RValue_makeStructWeak(cloneSource), RValue_makeInt32(0)};
    result = call(&vm, "variable_clone", shallowArgs, 2);
    CHECK(result.type == RVALUE_STRUCT && result.structInst != cloneSource);
    CHECK(VM_structGetVariableByVarId(result.structInst, 500, -1).structInst == cloneChild);
    RValue_free(&result);

    RValue_free(&callback);
    RValue_free(&stringCallback);
    RValue_free(&foreachCallback);
    RValue_free(&mapper);
    RValue_free(&numbers);
    RValue_free(&mappedNumbers);
    RValue_free(&methodCallArray);
    RValue_free(&concatValues);
    RValue_free(&empty);
    RValue_free(&values);
    for (int32_t i = 0; i < arrlen(runner.gmlBufferPool); ++i) free(runner.gmlBufferPool[i].data);
    arrfree(runner.gmlBufferPool);
    RunnerMouse_free(runner.mouse);
    arrfree(runner.dsMapPool);
    for (int32_t i = 0; i < arrlen(runner.structInstances); ++i) {
        Instance* structInstance = runner.structInstances[i];
        hmdel(runner.instancesById, structInstance->instanceId);
        Instance_freeContents(structInstance);
    }
    for (int32_t i = 0; i < arrlen(runner.structInstances); ++i) free(runner.structInstances[i]);
    arrfree(runner.structInstances);
    for (uint32_t i = 3; i < data.font.count; ++i) free(data.font.fonts[i].glyphs);
    free(data.font.fonts);
    hmfree(runner.instancesById);
    Instance_free(binding);
    Instance_free(vm.globalScopeInstance);
    shfree(vm.varNameMap);
    shfree(vm.builtinMap);
    printf("PASS: %d runtime regression checks\n", checks);
    return 0;
}
