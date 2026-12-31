#include "IW4x32Rays.hpp"

#include <unordered_map>

extern "C"
{
#include "backend/vk_rtx_map.h"
}

namespace Components::IW4x32Rays
{
  namespace
  {
    struct Mesh
    {
      std::vector<float> solid;
      std::vector<float> cut;
      std::vector<vk_rtx_cut> cutInfo;
    };

    struct Collected
    {
      std::vector<Mesh> meshes;
      std::vector<vk_rtx_instance> instances;
      std::vector<const void* const*> textures; // where each image keeps its texture (streaming replaces it)
      std::unordered_map<const void*, unsigned int> textureOf;
      std::unordered_map<const Game::XModel*, unsigned int> meshOf;
    };

    constexpr unsigned int NOT_CUT = ~0u;

    // Iterates through a material's textures to find and return the image associated with the "colorMap" texture
    // that is not a water map.
    const Game::GfxImage* ColorMap(const Game::Material* material)
    {
      for (unsigned int i = 0; material->textureTable && i < material->textureCount; i++)
      {
        const auto& texture = material->textureTable[i];

        if (texture.nameHash == Game::R_HashString("colorMap") && texture.semantic != Game::TS_WATER_MAP)
          return texture.u.image;
      }

      return nullptr;
    }

    // Whether light is stopped by this material: the opaque ones, and the ones with holes, whose texture
    // decides. Glass, decals, water and the sky let it through. A chain-link fence is drawn blended, beside the
    // decals; what tells it from them is that the game itself draws it into its shadow map, through its texture.
    bool Blocks(Collected& out, const Game::Material* material, unsigned int& texture)
    {
      texture = NOT_CUT;

      if (!material)
        return false;

      const bool blended = material->cameraRegion != 0;

      if (blended && (!material->techniqueSet ||
                      !material->techniqueSet->techniques[Game::TECHNIQUE_BUILD_SHADOWMAP_COLOR]))
        return false;

      const auto* image = ColorMap(material);

      if (image && image->mapType == 5) // a cube: the sky
        return false;

      if (material->info.name && std::strstr(material->info.name, "sky"))
        return false;

      if (blended && (!image || !image->texture.basemap))
        return false;

      bool tested = blended;

      for (unsigned int i = 0; material->stateBitsTable && i < material->stateBitsCount; i++)
      {
        const auto bits = material->stateBitsTable[i].loadBits[0];
        tested = tested || ((bits & Game::GFXS0_ATEST_DISABLE) == 0 && (bits & Game::GFXS0_ATEST_MASK) != 0);
      }

      if (!tested || !image || !image->texture.basemap)
        return true;

      const void* key = image->texture.basemap;
      const auto found = out.textureOf.find(key);

      if (found != out.textureOf.end())
      {
        texture = found->second;
      }
      else if (out.textures.size() < VK_RTX_TEXTURES)
      {
        texture = static_cast<unsigned int>(out.textures.size());
        out.textures.push_back(reinterpret_cast<const void* const*>(&image->texture.basemap));
        out.textureOf[key] = texture;
      }

      if (blended && texture == NOT_CUT) // no room for its holes: no shadow is better than a wall's
        return false;

      return true;
    }

    // Adds vertex positions to the mesh and optionally adds texture coordinates for cut rendering.
    template <typename Position, typename Uv>
    void Triangle(Mesh& mesh, const unsigned int texture, const unsigned int (&index)[3], Position position, Uv uv)
    {
      auto& to = texture == NOT_CUT ? mesh.solid : mesh.cut;

      for (const auto i : index)
      {
        const float* p = position(i);
        to.insert(to.end(), p, p + 3);
      }

      if (texture != NOT_CUT)
      {
        vk_rtx_cut cut{};
        cut.texture = texture;

        for (int k = 0; k < 3; k++)
          uv(index[k], &cut.uv[k * 2]);

        mesh.cutInfo.push_back(cut);
      }
    }

    // The map's own surfaces. False when the numbers do not hold together: then it is not a map this
    // file knows how to read, and no rays are better than wrong ones.
    bool Surfaces(Collected& out, const Game::GfxWorld* world)
    {
      const auto& draw = world->draw;
      auto& mesh = out.meshes.emplace_back();

      for (unsigned int i = 0; i < world->dpvs.staticSurfaceCount; i++)
      {
        const auto& surface = world->dpvs.surfaces[i];
        const auto& tris = surface.tris;
        unsigned int texture;

        if (static_cast<std::uint64_t>(tris.baseIndex) + tris.triCount * 3u > draw.indexCount)
          return false;

        if (!Blocks(out, surface.material, texture))
          continue;

        for (unsigned int t = 0; t < tris.triCount; t++)
        {
          unsigned int index[3];

          for (int k = 0; k < 3; k++)
          {
            index[k] = tris.firstVertex + draw.indices[tris.baseIndex + t * 3 + k];

            if (index[k] >= draw.vertexCount)
              return false;
          }

          Triangle(mesh, texture, index, [&](const unsigned int v) { return draw.vd.vertices[v].xyz; },
                   [&](const unsigned int v, float* uv)
                   {
                     uv[0] = draw.vd.vertices[v].texCoord[0];
                     uv[1] = draw.vd.vertices[v].texCoord[1];
                   });
        }
      }

      vk_rtx_instance self{};
      self.m[0] = self.m[5] = self.m[10] = 1.0f;
      out.instances.push_back(self);

      return true;
    }

    // Retrieves or creates a mesh for a given model, populating it with surface data if necessary.
    unsigned int ModelMesh(Collected& out, const Game::XModel* model)
    {
      const auto found = out.meshOf.find(model);

      if (found != out.meshOf.end())
        return found->second;

      const auto at = static_cast<unsigned int>(out.meshes.size());
      auto& mesh = out.meshes.emplace_back();
      const auto& lod = model->lodInfo[0];

      out.meshOf[model] = at;

      if (!lod.modelSurfs || !lod.modelSurfs->surfs)
        return at;

      for (unsigned int s = 0; s < lod.modelSurfs->numsurfs && lod.surfIndex + s < model->numsurfs; s++)
      {
        const auto& surface = lod.modelSurfs->surfs[s];
        unsigned int texture;

        if (!surface.verts0 || !surface.triIndices ||
            !Blocks(out, model->materialHandles[lod.surfIndex + s], texture))
          continue;

        for (unsigned int t = 0; t < surface.triCount; t++)
        {
          const unsigned int index[3] = {surface.triIndices[t * 3], surface.triIndices[t * 3 + 1],
                                         surface.triIndices[t * 3 + 2]};

          if (index[0] >= surface.vertCount || index[1] >= surface.vertCount || index[2] >= surface.vertCount)
            continue;

          Triangle(mesh, texture, index, [&](const unsigned int v) { return surface.verts0[v].xyz; },
                   [&](const unsigned int v, float* uv)
                   {
                     Game::vec2_t packed;
                     Game::Vec2UnpackTexCoords(surface.verts0[v].texCoord, &packed);
                     uv[0] = packed[1]; // a model's coordinates are packed the other way round
                     uv[1] = packed[0];
                   });
        }
      }

      return at;
    }

    // Collects and transforms model draw instances from the game world into a list of renderable instances.
    void Models(Collected& out, const Game::GfxWorld* world)
    {
      for (unsigned int i = 0; i < world->dpvs.smodelCount; i++)
      {
        const auto& from = world->dpvs.smodelDrawInsts[i];

        if (!from.model || from.model->numLods == 0)
          continue;

        vk_rtx_instance to{};
        to.mesh = ModelMesh(out, from.model);

        for (int r = 0; r < 3; r++)
        {
          for (int c = 0; c < 3; c++)
            to.m[r * 4 + c] = from.placement.axis[c][r] * from.placement.scale;

          to.m[r * 4 + 3] = from.placement.origin[r];
        }

        out.instances.push_back(to);
      }
    }

    // Retrieves the loaded graphics world by iterating through all available assets.
    const Game::GfxWorld* Loaded()
    {
      const Game::GfxWorld* world = nullptr;

      Game::DB_EnumXAssets(Game::XAssetType::ASSET_TYPE_GFXWORLD, [](Game::XAssetHeader header, void* to)
      {
        *static_cast<const Game::GfxWorld**>(to) = header.gfxWorld;
      }, &world, false);

      return world;
    }

    // Collects world geometry and probe data to initialize a ray tracing map structure.
    void HandOver(const Game::GfxWorld* world)
    {
      const auto& draw = world->draw;
      Collected out;

      if (!world->baseName || !draw.vd.vertices || !draw.indices || !world->dpvs.surfaces ||
          draw.vertexCount == 0 || draw.vertexCount > 8'000'000 || !Surfaces(out, world))
      {
        Logger::Print("r_rtEffects: this map's surfaces could not be read, so nothing is traced on it\n");
        return;
      }

      Models(out, world);

      std::vector<vk_rtx_mesh> meshes;
      std::vector<vk_rtx_probe> probes;
      vk_rtx_map map{};
      char why[160];

      for (const auto& mesh : out.meshes)
      {
        meshes.push_back({mesh.solid.data(), mesh.cut.data(), mesh.cutInfo.data(),
                          static_cast<unsigned int>(mesh.solid.size() / 9),
                          static_cast<unsigned int>(mesh.cutInfo.size())});
      }

      for (unsigned int i = 0; draw.reflectionProbes && draw.reflectionProbeOrigins && i < draw.reflectionProbeCount; i++)
      {
        const auto* image = draw.reflectionProbes[i];
        const auto* at = draw.reflectionProbeOrigins[i].origin;

        if (image)
          probes.push_back({image->texture.basemap, {at[0], at[1], at[2]}});
      }

      map.name = world->baseName;
      map.meshes = meshes.data();
      map.instances = out.instances.data();
      map.textures = out.textures.data();
      map.probes = probes.data();
      map.meshCount = static_cast<unsigned int>(meshes.size());
      map.instanceCount = static_cast<unsigned int>(out.instances.size());
      map.textureCount = static_cast<unsigned int>(out.textures.size());
      map.probeCount = static_cast<unsigned int>(probes.size());
      map.vertexBuffer = draw.vd.worldVb;

      if (!vk_rtx_world(&map, why, sizeof(why)))
        Logger::Print("r_rtEffects: {}\n", why);
    }
  }

  // Processes rendering effects and handles world data updates by checking if the map vertices have changed.
  void Frame(const int effects, const bool inMatch)
  {
    static const void* seen = nullptr; // the vertices of the map handed over: a new map has new ones
    static bool tried = false;

    vk_rtx_effects(static_cast<unsigned int>(effects));

    if (!effects)
      return;

    const auto* world = inMatch ? Loaded() : nullptr;
    const void* vertices = world ? static_cast<const void*>(world->draw.vd.worldVb) : nullptr;

    if (vertices != seen)
    {
      if (seen)
        vk_rtx_world(nullptr, nullptr, 0);

      seen = vertices;
      tried = false;
    }

    if (world && !tried && vk_rtx_wants_world())
    {
      tried = true; // once a map, whatever comes of it
      HandOver(world);
    }
  }
}
