#include "voxel_octree_node.h"
#include "voxel_terrain.h"
#include <algorithm>
#include <cmath>
#include <thread>
#include <tbb/global_control.h>
#include <tbb/task_group.h>

using namespace godot;

VoxelOctreeNode::VoxelOctreeNode(int size) : VoxelOctreeNode(nullptr, glm::vec3(0.0f), size)
{
}

VoxelOctreeNode::VoxelOctreeNode(VoxelOctreeNode *parent, const glm::vec3 center, int size)
    : OctreeNode(parent, center, size), _isMaterialized(0b00000000)
{
    if (_parent != nullptr)
    {
        LoD = _parent->LoD;
        _value = _parent->get_value();
        _isGenerated = _parent->_isGenerated;
        _material_index = _parent->_material_index;
    }
}

int VoxelOctreeNode::priority() const
{
    return LoD;
}

bool VoxelOctreeNode::is_dirty() const
{
    return _isDirty;
}

void VoxelOctreeNode::set_dirty(bool value)
{
    if (!_isDirty && value && _parent != nullptr)
    {
        _parent->set_dirty(true);
    }
    _isDirty = value;
}

// todo, make threadsafe. It's currently maybe fine (due to the way the scheduler is set up), but better safe than
// sorry.
void VoxelOctreeNode::update_if_dirty()
{
    if (!is_dirty())
        return;

    if (!is_leaf())
    {
        _value = 0.0f;
        _material_index = _children->at(0)->_material_index;
        _normal = glm::vec3(0.0f);

        int materialCount = 0;
        int alternative_material_index = 0;
        int solid_count = 0;

        for (const auto &child : *_children)
        {
            auto childValue = child->get_value();
            _value += childValue;

            if (childValue < 0)
            {
                solid_count++;
                auto child_material_index = child->get_material_index();
                if (child_material_index == _material_index)
                    materialCount++;
                else
                    alternative_material_index = child_material_index;
            }

            _normal += child->get_normal();
        }

        // Average over 8 children
        _value *= 0.125f;
        _material_index = (materialCount > solid_count / 2) ? _material_index : alternative_material_index;
        _normal = glm::normalize(_normal * 0.125f);
    }

    _isDirty = false;
}

bool VoxelOctreeNode::is_modified() const
{
    return _isModified;
}

float VoxelOctreeNode::get_value()
{
    update_if_dirty();
    return _value;
}

uint32_t VoxelOctreeNode::get_material_index()
{
    update_if_dirty();
    return _material_index;
}

glm::vec3 VoxelOctreeNode::get_normal()
{
    update_if_dirty();
    return _normal;
}

uint32_t VoxelOctreeNode::get_lod() const
{
    return LoD;
}

void VoxelOctreeNode::set_value(float value, glm::vec3 normal, int material_index)
{
    _value = value;
    _normal = normal;
    _material_index = material_index;
    _isDirty = false;
    if (_parent != nullptr)
    {
        _parent->set_dirty(true);
    }
}

void VoxelOctreeNode::mark_materialized()
{
    if (is_materialized())
        return; // already marked
    if (is_leaf())
    {
        _isMaterialized = 0b11111111;
    }
    else
    {
        for (size_t i = 0; i < 8; ++i)
        {
            _isMaterialized |= _children->at(i)->is_materialized() ? 1 : 0 << i;
        }
    }

    if (_parent != nullptr && is_materialized())
    {
        _parent->mark_materialized();
    }
}

bool VoxelOctreeNode::is_materialized()
{
    // return false;
    return _isMaterialized == 0b11111111;
}

JarVoxelChunk *VoxelOctreeNode::get_chunk() const
{
    return _chunk;
}

bool VoxelOctreeNode::is_chunk(const JarVoxelTerrain &terrain) const
{
    return _sizeLog2 == (LoD + terrain.get_chunk_size_log2());
}

bool VoxelOctreeNode::is_above_chunk(const JarVoxelTerrain &terrain) const
{
    return _sizeLog2 > (LoD + terrain.get_chunk_size_log2());
}

bool VoxelOctreeNode::is_above_min_chunk(const JarVoxelTerrain &terrain) const
{
    return _sizeLog2 > (terrain.get_chunk_size_log2());
}

bool VoxelOctreeNode::is_one_above_chunk(const JarVoxelTerrain &terrain) const
{
    return _sizeLog2 == (LoD + terrain.get_chunk_size_log2() + 1);
}

void VoxelOctreeNode::populateUniqueLoDValues(std::vector<int> &lodValues) const
{
    if (std::find(lodValues.begin(), lodValues.end(), LoD) == lodValues.end())
    {
        lodValues.push_back(LoD);
    }
    if (is_leaf())
        return;
    for (const auto &child : *_children)
    {
        child->populateUniqueLoDValues(lodValues);
    }
}

bool VoxelOctreeNode::is_enqueued() const
{
    return _isEnqueued;
}

void VoxelOctreeNode::finished_meshing_notify_parent_and_children() const
{
    if (_parent != nullptr)
    {
        _parent->delete_chunk();
    }
    if (!is_leaf())
    {
        for (auto &child : *_children)
        {
            child->delete_chunk();
        }
    }
}

bool VoxelOctreeNode::is_parent_enqueued() const
{
    return _parent == nullptr ? false : _parent->is_enqueued();
}

bool VoxelOctreeNode::is_any_children_enqueued() const
{
    if (is_leaf())
        return false;
    for (const auto &child : *_children)
    {
        if (child->is_enqueued())
            return true;
    }
    return false;
}

bool VoxelOctreeNode::should_delete_chunk(const JarVoxelTerrain &terrain) const
{
    return false;
}

uint16_t VoxelOctreeNode::compute_boundaries(const JarVoxelTerrain &terrain) const
{
    static const std::vector<glm::vec3> offsets = {glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0),
                                                   glm::vec3(0, -1, 0), glm::vec3(0, 0, 1), glm::vec3(0, 0, -1)};

    uint16_t boundaries = 0;
    const float el = edge_length(terrain.get_octree_scale());
    for (size_t i = 0; i < offsets.size(); ++i)
    {
        int l = terrain.lod_at(_center + el * offsets[i]);
        boundaries |= (LoD < l ? 1 : 0) << i;       // high to low
        boundaries |= (LoD > l ? 1 : 0) << (i + 8); // low to high
    }
    return boundaries;
}

void VoxelOctreeNode::build(JarVoxelTerrain &terrain)
{
    Ref<JarSignedDistanceField> sdf_ref = terrain.get_sdf();
    JarSignedDistanceField *sdf = sdf_ref.ptr();
    if (sdf == nullptr)
        return;

    const float octree_scale = terrain.get_octree_scale();

    std::vector<VoxelOctreeNode *> pending_updates;
    pending_updates.reserve(2048);

    if (terrain.get_parallel_octree_build())
    {
        const unsigned int hw_threads = std::max(1u, std::thread::hardware_concurrency());
        const int configured_threads = terrain.get_parallel_octree_thread_count();
        const unsigned int octree_threads =
            configured_threads > 0 ? static_cast<unsigned int>(configured_threads) : std::max(2u, hw_threads / 2);
        tbb::global_control octree_parallelism(tbb::global_control::max_allowed_parallelism, octree_threads);
        build_subtree(terrain, 0, pending_updates, sdf, octree_scale);
    }
    else
    {
        build_subtree(terrain, 0, pending_updates, sdf, octree_scale);
    }

    for (VoxelOctreeNode *node : pending_updates)
    {
        if (node != nullptr)
            node->queue_update(terrain);
    }
}

void VoxelOctreeNode::build_subtree(JarVoxelTerrain &terrain, int depth, std::vector<VoxelOctreeNode *> &pending_updates,
                                    JarSignedDistanceField *sdf, float octree_scale)
{
    LoD = terrain.desired_lod(*this);

    if (LoD < 0)
        return;

    if (!_isGenerated)
    {
        float value = sdf->distance(_center);
        glm::vec3 normal = terrain.need_normals() ? sdf->normal(_center) : glm::vec3(0.0f);
        set_value(value, normal, 0);
        const bool has_surface_here =
            std::abs(value) < (1 << _sizeLog2) * octree_scale * 1.44224957f * 1.75f;
        if (has_surface_here && (_sizeLog2 > LoD))
        {
            subdivide(octree_scale);
            _isGenerated = true;
        }
        // if we don't subdivide further, we mark it as a fully realized subtree
        if (is_leaf() && (_sizeLog2 > LoD || _sizeLog2 == min_size()))
        { //
            _isGenerated = true;
            mark_materialized();
            return;
        }
    }

    if (is_chunk(terrain) && !is_leaf() &&
        (_chunk == nullptr || (_chunk->get_boundaries() != compute_boundaries(terrain))))
        pending_updates.push_back(this);

    if (!is_leaf() && !(is_chunk(terrain) && (_chunk != nullptr)) && // || is_enqueued()
        (!is_materialized() || is_above_min_chunk(terrain)))
    {
        bool use_parallel_subtrees = terrain.get_parallel_octree_build() &&
                                     depth < terrain.get_parallel_octree_max_depth() &&
                                     static_cast<int>(_sizeLog2) >= terrain.get_parallel_octree_min_size_log2();

        if (use_parallel_subtrees)
        {
            std::array<std::vector<VoxelOctreeNode *>, 8> child_updates;
            tbb::task_group task_group;
            for (size_t child_index = 0; child_index < _children->size(); ++child_index)
            {
                VoxelOctreeNode *child_ptr = _children->at(child_index).get();
                task_group.run([child_ptr, &terrain, depth, &child_updates, child_index, sdf, octree_scale]()
                               { child_ptr->build_subtree(terrain, depth + 1, child_updates[child_index], sdf, octree_scale); });
            }
            task_group.wait();

            for (auto &updates : child_updates)
            {
                if (updates.empty())
                    continue;
                pending_updates.insert(pending_updates.end(), updates.begin(), updates.end());
            }
        }
        else
        {
            for (auto &child : *_children)
                child->build_subtree(terrain, depth + 1, pending_updates, sdf, octree_scale);
        }
    }

    if (!is_chunk(terrain))
        delete_chunk();
}

bool VoxelOctreeNode::has_surface(const JarVoxelTerrain &terrain, const float value)
{
    //(3*(1/2)^3)^(1/3) = 1.44224957 for d instead of r
    return std::abs(value) < (1 << _sizeLog2) * terrain.get_octree_scale() * 1.44224957f * 1.75f;
}

void VoxelOctreeNode::modify_sdf_in_bounds(JarVoxelTerrain &terrain, const ModifySettings &settings)
{
    if (settings.sdf.is_null())
    {
        UtilityFunctions::print("sdf settings invalid");
        return;
    }

    auto bounds = get_bounds(terrain.get_octree_scale());
    if (!settings.bounds.intersects(bounds))
        return;

    LoD = terrain.desired_lod(*this);
    if (!_isGenerated)
        set_value(terrain.get_sdf()->distance(_center),
                  terrain.need_normals() ? terrain.get_sdf()->normal(_center) : glm::vec3(0.0f), 0);

    float old_value = get_value();
    float sdf_value = settings.sdf->distance(settings.to_local(_center));
    float new_value;
    float blend_factor = 0.0f;
    glm::vec3 new_normal = get_normal();

    if (terrain.need_normals())
    {
        glm::vec3 old_normal = get_normal();
        glm::vec3 sdf_normal = settings.sdf->normal(settings.to_local(_center));
        new_value = SDF::apply_operation(settings.operation, old_value, old_normal, sdf_value, sdf_normal,
                                         settings.smooth_k, new_normal, blend_factor);
    }
    else
    {
        new_value = SDF::apply_operation(settings.operation, old_value, sdf_value, settings.smooth_k, blend_factor);
    }

    // ensure the node has children if it contains a surface
    if (has_surface(terrain, new_value)) // || has_surface(terrain, sdf_value)
        subdivide(terrain.get_octree_scale());
    else if (settings.bounds.encloses(bounds))
        prune_children();

    set_value(new_value, new_normal, blend_factor < 0.5f ? settings.material_index : get_material_index());
    _isModified = true;
    _isGenerated = true;
    // if (std::abs(new_value - old_value) > 0.01f)
    //     _nodeColor = glm::vec4(1, 0, 0, 1);

    if (is_leaf())
        mark_materialized();
    else // recurse down the tree
        for (auto &child : *_children)
            child->modify_sdf_in_bounds(terrain, settings);

    if (is_chunk(terrain))
        queue_update(terrain);
    else if (_chunk != nullptr)
        delete_chunk();
}

void VoxelOctreeNode::update_chunk(JarVoxelTerrain &terrain, ExtractedMeshData *chunkMeshData)
{
    _isEnqueued = false;
    finished_meshing_notify_parent_and_children();
    if (chunkMeshData == nullptr || !is_chunk(terrain))
    {
        delete_chunk();
        return;
    }

    if (_chunk == nullptr)
    {
        _chunk = terrain.acquire_chunk();
        if (_chunk == nullptr)
            return;
    }

    _chunk->update_chunk(terrain, this, chunkMeshData);
}

void VoxelOctreeNode::queue_update(JarVoxelTerrain &terrain)
{
    if (_isEnqueued)
        return;
    _isEnqueued = true;
    terrain.enqueue_chunk_update(*this);
}

void VoxelOctreeNode::delete_chunk()
{
    if (is_any_children_enqueued() || is_parent_enqueued())
        return;

    if (_chunk != nullptr)
    {
        if (JarVoxelTerrain *terrain = _chunk->get_terrain())
            terrain->release_chunk(_chunk);
        else
            _chunk->queue_free();
    }
    _chunk = nullptr;
}

void VoxelOctreeNode::get_voxel_leaves_in_bounds(const JarVoxelTerrain &terrain, const Bounds &bounds,
                                                 std::vector<VoxelOctreeNode *> &result)
{
    if (!get_bounds(terrain.get_octree_scale()).intersects(bounds))
        return;

    // LoD = terrain.get_lod()->desired_lod(*this);

    if (_sizeLog2 == LoD || (is_leaf() && _sizeLog2 >= LoD))
    {
        result.push_back(this);
        return;
    }

    if (is_chunk(terrain))
        for (auto &child : *_children) // use all the same LoD from here on out
            child->get_voxel_leaves_in_bounds(terrain, bounds, LoD, result);
    else
        for (auto &child : *_children)
            child->get_voxel_leaves_in_bounds(terrain, bounds, result);
}

void VoxelOctreeNode::get_voxel_leaves_in_bounds(const JarVoxelTerrain &terrain, const Bounds &bounds, const int LOD,
                                                 std::vector<VoxelOctreeNode *> &result)
{
    if (!get_bounds(terrain.get_octree_scale()).intersects(bounds) || (is_leaf() && _sizeLog2 > LOD))
        return;

    if (_sizeLog2 == LOD)
    {
        result.push_back(this);
        return;
    }

    for (auto &child : *_children)
        child->get_voxel_leaves_in_bounds(terrain, bounds, LOD, result);
}

void VoxelOctreeNode::get_voxel_leaves_in_bounds_excluding_bounds(const JarVoxelTerrain &terrain,
                                                                  const Bounds &acceptance_bounds,
                                                                  const Bounds &rejection_bounds, const int LOD,
                                                                  std::vector<VoxelOctreeNode *> &result)
{
    auto bounds = get_bounds(terrain.get_octree_scale());
    if (!acceptance_bounds.intersects(bounds) || (is_leaf() && _sizeLog2 > LOD))
        return;

    if (_sizeLog2 == LOD)
    {
        if (!rejection_bounds.intersects(bounds))
            result.push_back(this);
        return;
    }

    for (auto &child : *_children)
        child->get_voxel_leaves_in_bounds_excluding_bounds(terrain, acceptance_bounds, rejection_bounds, LOD, result);
}

std::unique_ptr<VoxelOctreeNode> VoxelOctreeNode::create_child_node(const glm::vec3 &center, uint32_t size)
{
    return std::make_unique<VoxelOctreeNode>(this, center, size);
}
