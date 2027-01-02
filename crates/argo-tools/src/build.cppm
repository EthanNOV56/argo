export module argo.build;

// Facade module re-exporting the public build, test, workspace, and tooling API
// (C++23 `export import` — analogous to Rust's `pub use`).
export import argo.build.ops;
export import argo.build.test;
export import argo.build.fuzz;
export import argo.build.metadata;
export import argo.build.bench_baseline;
export import argo.build.bloat;
export import argo.build.migrate;
export import argo.build.fmt;
export import argo.build.clippy;
export import argo.build.tree;
export import argo.build.pkg_config;
export import argo.build.xrepo;
export import argo.build.catalog;
export import argo.build.workspace;
export import argo.build.pkg_ops;
export import argo.build.script;
export import argo.build.deny;
export import argo.build.irim;
export import argo.build.doctor;
export import argo.build.ide;
export import argo.build.fix;
export import argo.build.timings;
export import argo.build.doc;
export import argo.cc;
