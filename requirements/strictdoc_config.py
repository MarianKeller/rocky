from strictdoc.api import ProjectConfig


def create_config():
    """Make the shared grammar available to the requirements documents."""
    return ProjectConfig(grammars={"@rocky-avionics": "rocky-avionics.sgra"})
