/**
 * @file llinrealmterrainquery.cpp
 * @brief InRealm scene-local terrain and water query primitives.
 */
#include "llviewerprecompiledheaders.h"
#include "llinrealmterrainquery.h"

#include <boost/json.hpp>
#include <limits>
#include <unordered_set>

namespace InRealm
{
namespace
{
bool readNumber(const boost::json::object& object, const char* key, double& out)
{
    const auto* value = object.if_contains(key);
    if (!value || !value->is_number())
        return false;
    if (value->is_int64())
        out = static_cast<double>(value->as_int64());
    else if (value->is_uint64())
        out = static_cast<double>(value->as_uint64());
    else
        out = value->as_double();
    return std::isfinite(out);
}

bool readInteger(const boost::json::object& object, const char* key, std::int32_t& out)
{
    double value = 0.0;
    if (!readNumber(object, key, value) ||
        value < std::numeric_limits<std::int32_t>::min() ||
        value > std::numeric_limits<std::int32_t>::max() ||
        std::floor(value) != value)
        return false;
    out = static_cast<std::int32_t>(value);
    return true;
}

bool readVersion(const boost::json::object& object, const char* key, std::uint64_t& out)
{
    const auto* value = object.if_contains(key);
    if (!value || !value->is_number())
        return false;
    if (value->is_int64())
    {
        const auto number = value->as_int64();
        if (number < 0) return false;
        out = static_cast<std::uint64_t>(number);
    }
    else if (value->is_uint64())
    {
        out = value->as_uint64();
    }
    else
    {
        const double number = value->as_double();
        if (!std::isfinite(number) || number < 0.0 ||
            number > static_cast<double>(std::numeric_limits<std::uint64_t>::max()) ||
            std::floor(number) != number)
            return false;
        out = static_cast<std::uint64_t>(number);
    }
    return true;
}

bool readString(const boost::json::object& object, const char* key, std::string& out)
{
    const auto* value = object.if_contains(key);
    if (!value || !value->is_string())
        return false;
    out.assign(value->as_string().data(), value->as_string().size());
    return true;
}

bool parseBody(const boost::json::value& value, WaterBodyDefinition& body, std::string& error)
{
    if (!value.is_object())
    {
        error = "water body must be an object";
        return false;
    }
    const auto& object = value.as_object();
    std::string type;
    if (!readString(object, "id", body.id) || body.id.empty() ||
        !readString(object, "type", type) ||
        !readInteger(object, "priority", body.priority) ||
        !readVersion(object, "version", body.version) ||
        !readNumber(object, "surfaceElevationZ", body.surface_elevation_z))
    {
        error = "water body identity, priority, version or surface elevation is invalid";
        return false;
    }

    if (type == "ocean") body.type = WaterBodyType::Ocean;
    else if (type == "lake") body.type = WaterBodyType::Lake;
    else if (type == "pool") body.type = WaterBodyType::Pool;
    else if (type == "stream") body.type = WaterBodyType::Stream;
    else
    {
        error = "unsupported water body type: " + type;
        return false;
    }

    const auto* boundary_value = object.if_contains("boundary");
    if (!boundary_value || !boundary_value->is_object())
    {
        error = "water body boundary is missing";
        return false;
    }
    const auto& boundary = boundary_value->as_object();
    std::string kind;
    if (!readString(boundary, "kind", kind))
    {
        error = "water body boundary kind is missing";
        return false;
    }
    if (kind == "global")
    {
        body.boundary_kind = WaterBoundaryKind::Global;
    }
    else if (kind == "ellipse")
    {
        body.boundary_kind = WaterBoundaryKind::Ellipse;
        if (!readNumber(boundary, "centerX", body.center_x) ||
            !readNumber(boundary, "centerY", body.center_y) ||
            !readNumber(boundary, "radiusX", body.radius_x) ||
            !readNumber(boundary, "radiusY", body.radius_y))
        {
            error = "ellipse boundary contains invalid coordinates or radii";
            return false;
        }
    }
    else if (kind == "polygon")
    {
        body.boundary_kind = WaterBoundaryKind::Polygon;
        const auto* points = boundary.if_contains("points");
        if (!points || !points->is_array())
        {
            error = "polygon boundary points are missing";
            return false;
        }
        for (const auto& point_value : points->as_array())
        {
            if (!point_value.is_object())
            {
                error = "polygon point must be an object";
                return false;
            }
            WaterPoint2D point;
            const auto& point_object = point_value.as_object();
            if (!readNumber(point_object, "x", point.x) ||
                !readNumber(point_object, "y", point.y))
            {
                error = "polygon point coordinates are invalid";
                return false;
            }
            body.polygon.push_back(point);
        }
    }
    else if (kind == "river-spline")
    {
        body.boundary_kind = WaterBoundaryKind::RiverSpline;
        const auto* points = boundary.if_contains("points");
        if (!points || !points->is_array())
        {
            error = "river spline points are missing";
            return false;
        }
        for (const auto& point_value : points->as_array())
        {
            if (!point_value.is_object())
            {
                error = "river spline point must be an object";
                return false;
            }
            const auto& point_object = point_value.as_object();
            WaterSplinePoint point;
            if (!readNumber(point_object, "x", point.x) ||
                !readNumber(point_object, "y", point.y) ||
                !readNumber(point_object, "surfaceElevationZ", point.surface_elevation_z) ||
                !readNumber(point_object, "widthMeters", point.width_meters) ||
                !readNumber(point_object, "flowSpeedMps", point.flow_speed_mps))
            {
                error = "river spline point contains invalid values";
                return false;
            }
            body.spline.push_back(point);
        }
    }
    else
    {
        error = "unsupported water boundary kind: " + kind;
        return false;
    }
    return true;
}
} // namespace

bool parseWaterRuntimeJson(
    const std::string& json,
    WaterBodyRegistry& registry,
    std::string& error)
{
    try
    {
        const boost::json::value root = boost::json::parse(json);
        if (!root.is_object())
        {
            error = "water.json root must be an object";
            return false;
        }
        const auto& root_object = root.as_object();
        const auto* runtime_value = root_object.if_contains("runtime");
        if (!runtime_value || !runtime_value->is_object())
        {
            error = "water.json runtime object is missing";
            return false;
        }
        const auto& runtime = runtime_value->as_object();
        std::int32_t schema_version = 0;
        std::string coordinate_system;
        if (!readInteger(runtime, "schemaVersion", schema_version) ||
            schema_version != 1 ||
            !readString(runtime, "coordinateSystem", coordinate_system) ||
            coordinate_system != "inrealm_z_up")
        {
            error = "unsupported water runtime schema or coordinate system";
            return false;
        }
        const auto* bodies_value = runtime.if_contains("bodies");
        if (!bodies_value || !bodies_value->is_array())
        {
            error = "water runtime bodies array is missing";
            return false;
        }
        if (bodies_value->as_array().size() > 1024)
        {
            error = "water runtime exceeds the 1024 body limit";
            return false;
        }

        std::vector<WaterBodyDefinition> parsed_bodies;
        parsed_bodies.reserve(bodies_value->as_array().size());
        std::unordered_set<std::string> body_ids;
        for (const auto& body_value : bodies_value->as_array())
        {
            WaterBodyDefinition body;
            if (!parseBody(body_value, body, error))
                return false;
            if (!body_ids.insert(body.id).second)
            {
                error = "duplicate water body ID: " + body.id;
                return false;
            }
            parsed_bodies.push_back(std::move(body));
        }

        const auto* waterfalls_value = runtime.if_contains("waterfalls");
        if (waterfalls_value)
        {
            if (!waterfalls_value->is_array() ||
                waterfalls_value->as_array().size() + parsed_bodies.size() > 1024)
            {
                error = "water runtime waterfalls array is invalid or exceeds the 1024 body limit";
                return false;
            }
            for (const auto& waterfall_value : waterfalls_value->as_array())
            {
                if (!waterfall_value.is_object())
                {
                    error = "waterfall curtain record must be an object";
                    return false;
                }
                const auto& waterfall = waterfall_value.as_object();
                const auto* top_value = waterfall.if_contains("top");
                const auto* bottom_value = waterfall.if_contains("bottom");
                const auto* mist_value = waterfall.if_contains("mistEnabled");
                if (!top_value || !top_value->is_object() ||
                    !bottom_value || !bottom_value->is_object() ||
                    !mist_value || !mist_value->is_bool())
                {
                    error = "waterfall top, bottom or mist flag is invalid";
                    return false;
                }
                WaterBodyDefinition body;
                body.type = WaterBodyType::Waterfall;
                body.boundary_kind = WaterBoundaryKind::WaterfallCurtain;
                body.priority = 30;
                body.version = 1;
                if (!readString(waterfall, "id", body.id) || body.id.empty() ||
                    !readNumber(top_value->as_object(), "x", body.waterfall_top.x) ||
                    !readNumber(top_value->as_object(), "y", body.waterfall_top.y) ||
                    !readNumber(top_value->as_object(), "z", body.waterfall_top.z) ||
                    !readNumber(bottom_value->as_object(), "x", body.waterfall_bottom.x) ||
                    !readNumber(bottom_value->as_object(), "y", body.waterfall_bottom.y) ||
                    !readNumber(bottom_value->as_object(), "z", body.waterfall_bottom.z) ||
                    !readNumber(waterfall, "widthMeters", body.waterfall_width_meters) ||
                    !readNumber(waterfall, "flowSpeedMps", body.waterfall_flow_speed_mps) ||
                    !readNumber(waterfall, "dropHeightMeters", body.waterfall_drop_height_meters))
                {
                    error = "waterfall curtain coordinates or parameters are invalid";
                    return false;
                }
                body.surface_elevation_z = body.waterfall_top.z;
                body.waterfall_mist_enabled = mist_value->as_bool();
                if (!body_ids.insert(body.id).second)
                {
                    error = "duplicate water body ID: " + body.id;
                    return false;
                }
                parsed_bodies.push_back(std::move(body));
            }
        }

        // Replace only after every record has parsed and validated successfully.
        WaterBodyRegistry validated;
        for (const auto& body : parsed_bodies)
        {
            if (!validated.upsert(body))
            {
                error = "water runtime body failed validation: " + body.id;
                return false;
            }
        }
        registry.clear();
        for (const auto& body : parsed_bodies)
        {
            if (!registry.upsert(body))
            {
                registry.clear();
                error = "water runtime registry update failed: " + body.id;
                return false;
            }
        }
        error.clear();
        return true;
    }
    catch (const std::exception& exception)
    {
        error = std::string("water runtime JSON parse failed: ") + exception.what();
        return false;
    }
}
} // namespace InRealm
