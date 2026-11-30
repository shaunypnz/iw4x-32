-- IW4x-32: SDL2 - the window of the native Vulkan renderer (src/Utils/SDL2/).
--
-- The native runtime already opens its windows with SDL2 (iw4x32/native/Makefile links it), so the
-- window a Vulkan surface goes on is an SDL2 window and the native path needs no second window
-- system. The iw4x.dll build is a different animal: 32-bit MSVC with no SDL2 to compile or link
-- against, and a window that is the game's own HWND.
--
-- Nothing is vendored here - SDL2 is a system library, not something we ship:
--   native (gcc/clang) - the toolchain's own SDL2, found with pkg-config sdl2 or sdl2-config. That is
--     what iw4x32/native/Makefile does, and what iw4x32/tools/vulkan_surface_test.sh does to compile
--     src/Utils/SDL2/ with the native toolchain.
--   the MSVC project (generate-linux.sh, the CI release) - an SDL2 development folder named by
--     --sdl2=PATH, by SDL2_DIR, or vendored at deps/sdl2.
--
-- When neither is in reach, IW4X32_NO_SDL2 is defined and the SDL2 calls of src/Utils/SDL2/ compile
-- out with a reason: the same rule deps/premake/vulkan.lua sets for the Vulkan loader, so a build
-- without the library says "not built here" instead of failing at link time three minutes in.
sdl2 = {
  source = path.join(dependencies.basePath, "sdl2"),
}

function sdl2.import()
  local found = sdl2.detect()

  if found then
    includedirs {found.include}

    if found.lib then
      libdirs {found.lib}
      links {"SDL2"}
    end
  else
    defines {"IW4X32_NO_SDL2"}
  end
end

-- The first folder that holds an SDL2 development tree, or nil. --sdl2=PATH wins over the environment
-- so a build can name the SDL2 it means (premake leaves an option given without a value as an empty
-- string); a vendored deps/sdl2 is the last resort, never the first.
function sdl2.detect()
  local roots = {}
  local named = _OPTIONS["sdl2"]

  if named and named ~= "" then
    table.insert(roots, named)
  end

  if os.getenv("SDL2_DIR") then
    table.insert(roots, os.getenv("SDL2_DIR"))
  end

  table.insert(roots, sdl2.source)

  for i, root in pairs(roots) do
    -- SDL2 ships its headers as <SDL2/SDL.h>, which is how src/Utils/SDL2/ includes them: the folder on
    -- the include path is the one that HOLDS the SDL2 folder, never the SDL2 folder itself.
    for _, include in pairs({"include", ""}) do
      local includeDir = path.join(root, include)

      if os.isfile(path.join(includeDir, "SDL2", "SDL.h")) then
        local found = {root = root, include = includeDir, lib = nil}

        for _, lib in pairs({"Lib32", "Lib", "lib"}) do
          local libDir = path.join(root, lib)

          if os.isfile(path.join(libDir, "SDL2.lib")) or os.isfile(path.join(libDir, "SDL2.dll.a")) then
            found.lib = libDir
            break
          end
        end

        return found
      end
    end
  end

  return nil
end

function sdl2.project()
  -- the library is not ours to build: there is nothing here
end

table.insert(dependencies, sdl2)
