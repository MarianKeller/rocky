from strictdoc.api import ProjectConfig


def create_config():
    """Make the shared grammar available to the requirements documents."""
    # The Markdown guides link to repository sources outside the self-contained HTML tree.
    return ProjectConfig(
        grammars={"@rocky-avionics": "rocky-avionics.sgra"},
        exclude_doc_paths=["*.md", "**/*.md"],
    )
