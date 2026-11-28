#ifndef PYUNREALSDK_UNSAFE_H
#define PYUNREALSDK_UNSAFE_H

#include "pyunrealsdk/pch.h"

#ifdef PYUNREALSDK_INTERNAL

namespace pyunrealsdk::unsafe {

/**
 * @brief Registers everything needed for the unsafe module.
 *
 * @param mod The module to register within.
 */
void register_module(py::module_& mod);

}  // namespace pyunrealsdk::unsafe

#endif

#endif /* PYUNREALSDK_UNSAFE_H */
