# The explorer's mapping and route planning, shared by the example robots
# (firmware/examples/explorer and firmware/examples/saboteur). A project uses
# it by adding firmware/examples/components to EXTRA_COMPONENT_DIRS.
idf_component_register(SRCS "maze_explorer.c"
                       INCLUDE_DIRS "include"
                       REQUIRES robot)
