export module game.application;

export import :world_job;
export import :worldgen_workshop;
export import :session_service;
export import :presentation;
export import :simulation_controller;
export import :world_session;
export import :diagnostics;
export import :tools;
export import :workshop_documents;
export import :world_acceptance;
export import :display_session;
export import :terrain_exercise;

export [[nodiscard]] int runGame(int argc, char *argv[]);
