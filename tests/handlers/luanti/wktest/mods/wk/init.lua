-- No map to make, so no other mod is needed.
core.set_mapgen_setting("mg_name", "singlenode", true)

local world = core.get_worldpath()
-- After the first server step: the server is up.
core.after(0, function()
	core.safe_file_write(world .. "/ready.txt", "")
end)
-- Runs only in a clean shutdown, before the world is saved.
core.register_on_shutdown(function()
	core.safe_file_write(world .. "/shutdown.txt", "")
end)
