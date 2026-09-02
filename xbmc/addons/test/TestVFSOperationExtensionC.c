/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/vfs_operations.h"

#include <stddef.h>

_Static_assert(offsetof(VFS_OPERATION_ID, generation) == 8, "VFS operation ABI layout");
_Static_assert(sizeof(VFS_OPERATION_ID) == 40, "VFS operation ABI size");
_Static_assert(offsetof(VFS_OPERATION_RESULT, operation) == 8, "VFS result ABI layout");
_Static_assert(sizeof(VFS_OPERATION_RESULT) == 72, "VFS result ABI size");
_Static_assert(sizeof(VFS_OPERATION_CAPABILITIES) == 16, "VFS capability ABI size");
