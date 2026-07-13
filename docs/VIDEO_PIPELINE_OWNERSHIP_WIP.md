# Video Pipeline Explicit Ownership WIP

## Purpose

This document records the current ownership pipeline redesign.

## Core finding

VAAPI failures may be downstream symptoms.

Possible chain:

ownership leak
    |
    v
render buffers exhausted
    |
    v
decoder cannot obtain surfaces
    |
    v
VAAPI timeout

The decoder should not be modified until ownership correctness is established.

## Current ownership model

Frames now carry:

- epoch
- sequence
- timeline generation

Render handles carry:

- slot index
- generation

Ownership transitions:

FREE
 |
 v
QUEUED
 |
 v
PRESENT
 |
 v
RETIRING
 |
 v
FREE

## Current audit targets

- m_presentsource lifetime
- m_presentsourcePast lifetime
- m_retiring transitions
- reset paths
- discard paths
- renderer release ownership
- legacy buffer release paths

