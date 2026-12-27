# One line per editor shader: editor_add_shader(<name> STAGES <stage>...) compiles <name>.slang.
editor_add_shader(shell_backdrop STAGES vertex fragment)
editor_add_shader(kawase_blur STAGES vertex fragment)
editor_add_shader(shell_copy STAGES vertex fragment)
editor_add_shader(imgui_ui STAGES vertex fragment)
editor_add_shader(selection_outline STAGES vertex fragment)
