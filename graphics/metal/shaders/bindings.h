#pragma once

// Persisted IDs in programs.sha256. Translate the Mesa
// compiler's enum at compile time. Only these bindings are consumed here.
enum {
    PECTIN_LITERAL = 0,
    PECTIN_VIEWPORT_X_SCALE = 2,
    PECTIN_VIEWPORT_Y_SCALE = 3,
    PECTIN_VIEWPORT_Z_OFFSET = 4,
    PECTIN_VIEWPORT_Z_SCALE = 5,
    PECTIN_TMU_CONFIG_P0 = 6,
    PECTIN_TMU_CONFIG_P1 = 7,
    PECTIN_SSBO_OFFSET = 19,
    PECTIN_WORK_GROUP_BASE = 29,
    PECTIN_INLINE_UBO = 37,
};
