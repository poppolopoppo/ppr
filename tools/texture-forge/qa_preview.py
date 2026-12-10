#!/usr/bin/env python3
"""Compatibility entry point for the standalone installed-DDS preview."""

from forge.qa.preview import build_data, decode_dds, decode_normal, main

if __name__ == "__main__":
    main()
