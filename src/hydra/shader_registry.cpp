/* SPDX-FileCopyrightText: 2026 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "hydra/shader_registry.h"
#include "hydra/material.h"

#include "graph/node_enum.h"
#include "graph/node_type.h"
#include "scene/shader_nodes.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/staticTokens.h>
#include <pxr/usd/sdr/shaderNode.h>
#include <pxr/usd/sdr/shaderProperty.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((cycles, "cycles"))
    ((identifierPrefix, "cycles_"))
);
// clang-format on

namespace {

/* Convert Cycles sockets into Sdr types.
 * The Sdr Registry does not support 2D datatypes and registers POINT2 as a vector instead. */
const TfToken &SocketToSdr(const ccl::SocketType::Type type)
{
    switch (type) {
        case ccl::SocketType::BOOLEAN:
        case ccl::SocketType::BOOLEAN_ARRAY:
        case ccl::SocketType::INT:
        case ccl::SocketType::INT_ARRAY:
        case ccl::SocketType::UINT:
        case ccl::SocketType::UINT64:
            return SdrPropertyTypes->Int;
        case ccl::SocketType::FLOAT:
        case ccl::SocketType::FLOAT_ARRAY:
            return SdrPropertyTypes->Float;
        case ccl::SocketType::COLOR:
        case ccl::SocketType::COLOR_ARRAY:
            return SdrPropertyTypes->Color;
        case ccl::SocketType::VECTOR:
        case ccl::SocketType::VECTOR_ARRAY:
        case ccl::SocketType::POINT2:
        case ccl::SocketType::POINT2_ARRAY:
            return SdrPropertyTypes->Vector;
        case ccl::SocketType::POINT:
        case ccl::SocketType::POINT_ARRAY:
            return SdrPropertyTypes->Point;
        case ccl::SocketType::NORMAL:
        case ccl::SocketType::NORMAL_ARRAY:
            return SdrPropertyTypes->Normal;
        case ccl::SocketType::TRANSFORM:
        case ccl::SocketType::TRANSFORM_ARRAY:
            return SdrPropertyTypes->Matrix;
        case ccl::SocketType::CLOSURE:
            return SdrPropertyTypes->Terminal;
        case ccl::SocketType::STRING:
        case ccl::SocketType::STRING_ARRAY:
        case ccl::SocketType::NODE:
        case ccl::SocketType::NODE_ARRAY:
        case ccl::SocketType::ENUM:
            return SdrPropertyTypes->String;
        default:
            return SdrPropertyTypes->Unknown;
    }
}

/* Read the socket's default out of the static storage Cycles keeps for it.
 * Returns an empty VtValue for types without a meaningful scalar default. */
VtValue SocketDefaultValue(const ccl::SocketType &socket)
{
    const void *const value = socket.default_value;

    if (value == nullptr || socket.is_array()) {
        return VtValue();
    }

    switch (socket.type) {
        case ccl::SocketType::BOOLEAN:
            return VtValue(static_cast<int>(*static_cast<const bool *>(value)));
        case ccl::SocketType::INT:
            return VtValue(*static_cast<const int *>(value));
        case ccl::SocketType::UINT:
            return VtValue(static_cast<int>(*static_cast<const uint32_t *>(value)));
        case ccl::SocketType::FLOAT:
            return VtValue(*static_cast<const float *>(value));
        case ccl::SocketType::COLOR:
        case ccl::SocketType::VECTOR:
        case ccl::SocketType::POINT:
        case ccl::SocketType::NORMAL: {
            const ccl::float3 v = *static_cast<const ccl::float3 *>(value);
            return VtValue(GfVec3f(v.x, v.y, v.z));
        }
        case ccl::SocketType::POINT2: {
            const ccl::float2 v = *static_cast<const ccl::float2 *>(value);
            return VtValue(GfVec3f(v.x, v.y, 0.0f));
        }
        case ccl::SocketType::STRING: {
            const char *const text = static_cast<const ccl::ustring *>(value)->c_str();
            return VtValue(text != nullptr ? std::string(text) : std::string());
        }
        case ccl::SocketType::ENUM: {
            /* Enums are exposed as strings, which the delegate accepts by name. */
            const int index = *static_cast<const int *>(value);
            if (socket.enum_values != nullptr && socket.enum_values->exists(index)) {
                return VtValue(std::string((*socket.enum_values)[index].c_str()));
            }
            return VtValue();
        }
        default:
            return VtValue();
    }
}

/* Expose an enum socket's names so the host can build a menu for it. */
SdrOptionVec SocketOptions(const ccl::SocketType &socket)
{
    SdrOptionVec options;
    if (socket.type != ccl::SocketType::ENUM || socket.enum_values == nullptr) {
        return options;
    }

    /* Sort by enum value, NodeEnum iteration order is unspecified. */
    std::vector<std::pair<int, ccl::ustring>> entries;
    for (const auto &entry : *socket.enum_values) {
        entries.emplace_back(entry.second, entry.first);
    }

    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });

    for (const auto &entry : entries) {
        const TfToken name(entry.second.c_str());
        options.emplace_back(name, name);
    }

    return options;
}

SdrShaderPropertyUniquePtr MakeProperty(const ccl::SocketType &socket, const bool isOutput)
{
    const TfToken &type = SocketToSdr(socket.type);

    SdrTokenMap metadata;
    /* Cycles arrays have variable length, so arraySize is 0 with IsDynamicArray set. */
    if (socket.is_array()) {
        metadata[SdrPropertyMetadata->IsDynamicArray] = "1";
    }
    if (!socket.ui_name.empty()) {
        metadata[SdrPropertyMetadata->Label] = socket.ui_name.c_str();
    }

    /* Sdr has no boolean type, so we set the widget type instead */
    if (socket.type == ccl::SocketType::BOOLEAN) {
        metadata[SdrPropertyMetadata->Widget] = "checkBox";
    }

    /* IsAssetIdentifier marks the string as a file, instead of a string */
    if (socket.type == ccl::SocketType::STRING && socket.name == ccl::ustring("filename")) {
        metadata[SdrPropertyMetadata->IsAssetIdentifier] = "1";
    }

    /* Only sockets Cycles marks as LINKABLE may take a connection */
    if (!isOutput && (socket.flags & ccl::SocketType::LINKABLE) == 0) {
        metadata[SdrPropertyMetadata->Connectable] = "0";
    }

    return std::make_unique<SdrShaderProperty>(
        TfToken(HD_CYCLES_NS::SanitizeName(socket.name.string())),
                                               type,
                                               SocketDefaultValue(socket),
                                               isOutput,
                                               /*arraySize=*/0,
                                               metadata,
                                               SdrTokenMap(),
                                               SocketOptions(socket));
}

/* Shading context, from the kind of closure the node outputs. */
TfToken NodeContext(const ccl::NodeType &nodeType)
{
    for (const ccl::SocketType &socket : nodeType.outputs) {
        if (socket.type == ccl::SocketType::CLOSURE) {
            return socket.name == ccl::ustring("volume") ? SdrNodeContext->Volume :
                                                            SdrNodeContext->Surface;
        }
        if (socket.name == ccl::ustring("displacement")) {
            return SdrNodeContext->Displacement;
        }
    }
    return SdrNodeContext->Pattern;
}

}  // namespace

SdrShaderNodeDiscoveryResultVec SdrCyclesDiscoveryPlugin::DiscoverShaderNodes(
    const Context & /*context*/)
{
    SdrShaderNodeDiscoveryResultVec results;
    
    for (const ccl::ustring &typeName : ccl::NodeType::type_names()) {
        const ccl::NodeType *nodeType = ccl::NodeType::find(typeName);
        if (!nodeType || nodeType->type != ccl::NodeType::SHADER) {
            continue;
        }

        const std::string name = nodeType->name.string();

        /* Skip nodes that only the shader graph creates internally. */
        if (name.starts_with("convert_") || name == "output" || name == "set_normal" ||
            name == "mix_closure_weight")
        {
            continue;
        }

        results.emplace_back(TfToken(_tokens->identifierPrefix.GetString() + name),
                             SdrVersion(1, 0).GetAsDefault(),
                             name,
                             _tokens->cycles,  // family
                             _tokens->cycles,  // discoveryType
                             _tokens->cycles,  // sourceType
                             std::string(),    // uri
                             std::string()     // resolvedUri
        );
    }

    return results;
}

const SdrStringVec &SdrCyclesDiscoveryPlugin::GetSearchURIs() const
{
    static const SdrStringVec empty;
    return empty;
}

SdrShaderNodeUniquePtr SdrCyclesParserPlugin::ParseShaderNode(
    const SdrShaderNodeDiscoveryResult &discoveryResult)
{
    const ccl::NodeType *nodeType = ccl::NodeType::find(ccl::ustring(discoveryResult.name));

    if (!nodeType) {
        return GetInvalidShaderNode(discoveryResult);
    }

    SdrTokenMap nodeMetadata;
    nodeMetadata[SdrNodeMetadata->Label] = nodeType->name.string();

    const TfToken context = NodeContext(*nodeType);

    SdrShaderPropertyUniquePtrVec properties;
    for (const ccl::SocketType &socket : nodeType->inputs) {
        /* Internal sockets are set by Cycles itself, not by the user. */
        if (socket.flags & ccl::SocketType::INTERNAL) {
            continue;
        }
        properties.push_back(MakeProperty(socket, /*isOutput*/ false));
    }

    for (const ccl::SocketType &socket : nodeType->outputs) {
        properties.push_back(MakeProperty(socket, /*isOutput*/ true));
    }

    return std::make_unique<SdrShaderNode>(discoveryResult.identifier,
                                           discoveryResult.version,
                                           discoveryResult.name,
                                           discoveryResult.family,
                                           context,
                                           discoveryResult.sourceType,
                                           discoveryResult.uri,
                                           discoveryResult.resolvedUri,
                                           std::move(properties),
                                           nodeMetadata);
}

const SdrTokenVec &SdrCyclesParserPlugin::GetDiscoveryTypes() const
{
    static const SdrTokenVec types = {_tokens->cycles};
    return types;
}

const TfToken &SdrCyclesParserPlugin::GetSourceType() const
{
    return _tokens->cycles;
}

SDR_REGISTER_DISCOVERY_PLUGIN(SdrCyclesDiscoveryPlugin)
SDR_REGISTER_PARSER_PLUGIN(SdrCyclesParserPlugin)

PXR_NAMESPACE_CLOSE_SCOPE
