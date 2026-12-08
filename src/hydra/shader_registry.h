/* SPDX-FileCopyrightText: 2026 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "hydra/config.h"

#include <pxr/usd/sdr/declare.h>
#include <pxr/usd/sdr/discoveryPlugin.h>
#include <pxr/usd/sdr/parserPlugin.h>

PXR_NAMESPACE_OPEN_SCOPE

/* Publishes every Cycles shader node into the USD shader definition registry.
 *
 * The node set is read from Cycles' own `NodeType` registry at runtime rather
 * than generated ahead of time, so the nodes exposed to the host application
 * are always exactly those of the Cycles version this plugin is linked
 * against.
 *
 * The identifiers produced here (`cycles_<node name>`) are the ones the render
 * delegate's material translation accepts, see `HdCyclesMaterial::Sync` in
 * material.cpp. */

/* The Sdr Discovery plugin is used by Hydra to find any custom shaders.
 * DCCs like Houdini will automatically register these nodes into the Sdr.Registry()
 * in which python scripts can then read to generate UI elements. */
class SdrCyclesDiscoveryPlugin final : public SdrDiscoveryPlugin {
 public:
  SdrCyclesDiscoveryPlugin() = default;
  ~SdrCyclesDiscoveryPlugin() = default;

  SdrShaderNodeDiscoveryResultVec DiscoverShaderNodes(const Context &context) override;

  const SdrStringVec &GetSearchURIs() const override;

};

/* The Sdr Parser Plugin is used to by hydra to convert Cycles' nodes into
 * USD compatible node types. Inputs, Parameters, Outputs, and custom metadata
 * can be added to the node for DCCs to use in their own integrations. */
class SdrCyclesParserPlugin final : public SdrParserPlugin {
 public:
  SdrCyclesParserPlugin() = default;
  ~SdrCyclesParserPlugin() = default;

  SdrShaderNodeUniquePtr ParseShaderNode(const SdrShaderNodeDiscoveryResult &result) override;

  const SdrTokenVec &GetDiscoveryTypes() const override;

  const TfToken &GetSourceType() const override;
};

PXR_NAMESPACE_CLOSE_SCOPE
