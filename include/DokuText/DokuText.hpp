#pragma once

// Public entry point for the complete DokuText API. Libraries that use only
// one layer can include its dedicated header to reduce compile dependencies.
#include <DokuText/Types.hpp>
#include <DokuText/Diagnostics.hpp>
#include <DokuText/RendererContract.hpp>
#include <DokuText/Layout.hpp>
#include <DokuText/InputGeometry.hpp>
#include <DokuText/Atlas.hpp>
#include <DokuText/TextSystem.hpp>
#include <DokuText/LowLevel.hpp>
