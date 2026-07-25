add_subdirectory(submodules)

if (BUILD_APP AND DISCORD_ENABLED)
    add_subdirectory(discord)
endif ()
