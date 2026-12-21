# AI Agent Instructions

## Project

ARISE (Adaptive Runtime for Inference Service Continuity at the Edge)

## Objective

Develop a production-grade Linux-native adaptive runtime platform for Edge AI systems.

## Language

- C++20

## Build System

- Modern CMake

## Development Platform

- Ubuntu 24.04 LTS

## Testing Platform

- Raspberry Pi OS (64-bit)

## Target Deployment

Any modern Linux distribution.

## Engineering Rules

- Production-quality code only
- No placeholder implementations
- No TODO comments
- Follow SOLID principles
- Use RAII
- Thread-safe design
- Exception-safe code
- Modern C++20 practices
- Unit-test every public component

## Workflow

Before modifying code:

1. Read README.md
2. Read ARCHITECTURE.md
3. Read ARISE_STATUS_REPORT.md
4. Read documentation in docs/

Never modify public interfaces without approval.

Every change must:

- Build successfully
- Pass tests
- Preserve architecture