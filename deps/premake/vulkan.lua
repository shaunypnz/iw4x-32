-- IW4x-32: the Vulkan SDK.
--
-- The headers are vendored (deps/vulkan/include, see deps/vulkan/README.md): every build - local, CI, a
-- release runner - compiles the Vulkan sources against one known header set with no setup step.
--
-- The import library is NOT vendored, because vulkan-1 is the machine's loader, not a dependency we ship:
--   Linux - the direct Vulkan backend dlopens libvulkan.so.1 (or $IW4X_VULKAN_LIB) and takes its entry points
--     from vkGetInstanceProcAddr, so the checks can see which loader answered (iw4x32/native/src/backend/
--     vk_backend.c). Linking a loader would hide that.
--   Windows (the iw4x.dll build) - linking needs vulkan-1.lib from an installed SDK. When one is on this
--     machine it is linked; when it is not, IW4X32_VULKAN_NO_LOADER is defined and a direct Vulkan call is a
--     compile error pointing at the rule, instead of a link error three minutes into the build.
vulkan = {
  source = path.join(dependencies.basePath, "vulkan"),
}

function vulkan.import()
  vulkan.includes()

  local libdir = vulkan.libdir()
  if libdir then
    libdirs {libdir}
    links {"vulkan-1"}
  else
    defines {"IW4X32_VULKAN_NO_LOADER"}
  end
end

function vulkan.includes()
  includedirs {
    path.join(vulkan.source, "include"),
  }
end

-- The first folder that holds a vulkan-1.lib, or nil. --vulkan-sdk=PATH wins over the environment so a
-- build can name the SDK it means (premake leaves an option given without a value as an empty string).
function vulkan.libdir()
  local dirs = {}
  local sdk = _OPTIONS["vulkan-sdk"]

  if sdk and sdk ~= "" then
    table.insert(dirs, path.join(sdk, "Lib32"))
    table.insert(dirs, path.join(sdk, "Lib"))
  end

  if os.getenv("VULKAN_SDK") then
    table.insert(dirs, path.join(os.getenv("VULKAN_SDK"), "Lib32"))
    table.insert(dirs, path.join(os.getenv("VULKAN_SDK"), "Lib"))
  end

  if os.getenv("VULKAN_LIBS") then
    table.insert(dirs, os.getenv("VULKAN_LIBS"))
  end

  table.insert(dirs, path.join(vulkan.source, "Lib/x86"))
  table.insert(dirs, path.join(vulkan.source, "Lib"))

  for i, dir in pairs(dirs) do
    if os.isfile(path.join(dir, "vulkan-1.lib")) then
      return dir
    end
  end

  return nil
end

function vulkan.project()
  -- header-only: there is nothing here to build
end

table.insert(dependencies, vulkan)
