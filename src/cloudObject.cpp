#include <chrono>
#include <future>
#include "cloudObject.h"
#include <unordered_map>
#include "units.h"
#include <fstream>
#include <nlohmann/json.hpp>
#include <glad/gl.h>
#include <iostream>
#include <cstring>

// ── GPU particle struct matching the compute shader layout ──
// Must match barnesHutForce.glsl: Particle { vec4 posM; vec4 velP; }
struct GPUParticle {
  float px, py, pz, mass;   // posM
  float vx, vy, vz, pad;    // velP
};

// ── GPU big body struct matching the compute shader layout ──
struct GPUBigBody {
  float px, py, pz, mass;   // posM
};

// One dark-matter halo per simulated cloud, in the shared sim frame. Matches
// the `Halo` struct in barnesHutForce.glsl (two vec4, 32 bytes).
struct GPUHalo {
  float cx, cy, cz, vFlat;   // centre (sim frame) + flat rotation speed
  float rCore, pad0, pad1, pad2;
};

// ── Helper: compile a compute shader from file ──
static GLuint compileComputeShader(const std::string& path) {
  std::ifstream f(path);
  if (!f) {
    std::cerr << "[BH] Cannot open shader: " << path << "\n";
    return 0;
  }
  std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  GLuint s = glCreateShader(GL_COMPUTE_SHADER);
  const char* c = src.c_str();
  glShaderSource(s, 1, &c, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char buf[1024];
    glGetShaderInfoLog(s, 1024, nullptr, buf);
    std::cerr << "[BH] Shader compile error: " << buf << "\n";
    glDeleteShader(s);
    return 0;
  }
  GLuint prog = glCreateProgram();
  glAttachShader(prog, s);
  glLinkProgram(prog);
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (!ok) {
    char buf[1024];
    glGetProgramInfoLog(prog, 1024, nullptr, buf);
    std::cerr << "[BH] Program link error: " << buf << "\n";
    glDeleteProgram(prog);
    glDeleteShader(s);
    return 0;
  }
  glDeleteShader(s);
  return prog;
}

// ── Virial scaling ──────────────────────────────────────────────────────────
void CloudObject::applyVirialScale(float s) {
  if (s <= 0.0f || s == 1.0f) return;
  auto& particles = renderedObject.cloudParticles;
  auto& mesh = renderedObject.UVObjectMeshBuffer;
  if (particles.empty()) { renderedObject.Rescale(s, 1.0f); return; }   // a catalogue star field has no particles
  float invSqrtS = 1.0f / std::sqrt(s);
  for (int i = 0; i < (int)particles.size(); i++) {
    particles[i].position.x *= s;
    particles[i].position.y *= s;
    particles[i].position.z *= s;
    particles[i].velocity.x *= invSqrtS;
    particles[i].velocity.y *= invSqrtS;
    particles[i].velocity.z *= invSqrtS;
    if (i * 3 + 2 < (int)mesh.size()) {
      mesh[i*3]   = particles[i].position.x;
      mesh[i*3+1] = particles[i].position.y;
      mesh[i*3+2] = particles[i].position.z;
    }
  }
}

// ── FrameStore lazy initialisation ──────────────────────────────────────────
void CloudObject::ensureFrameStore() {
  if (frameStore) return;
  // SIMULATABLE particles only. cloudParticleCount() reports the GPU star
  // count for a chunked starfield whose cloudParticles is EMPTY — sizing a
  // record from it made frameStore->push memcpy from a null snapshot vector.
  int count = (int)renderedObject.cloudParticles.size();
  if (count <= 0) return;
  size_t recordBytes = static_cast<size_t>(count) * sizeof(ParticleSnapshot);
  frameStore = std::make_unique<FrameStore>(recordBytes);
}

// ── Helper: restore particle state from a FrameStore record ─────────────────
static void restoreFromRecord(const void* record, int particleCount,
                              RenderedObject& renderedObject) {
  std::vector<ParticleSnapshot> snaps(particleCount);
  std::memcpy(snaps.data(), record, particleCount * sizeof(ParticleSnapshot));
  renderedObject.setParticleSnapshots(snaps);
}

// ── GPU init / destroy ──────────────────────────────────────────────────────
void CloudObject::initGPU() {
  if (gpuInitialized) return;

  bhProgram = compileComputeShader("src/shaders/barnesHutForce.glsl");
  if (!bhProgram) {
    std::cerr << "[BH] Failed to init compute shader, falling back to CPU\n";
    computeMethod = CloudComputeMethod::CPU;
    return;
  }

  // Cache uniform locations
  locParticleCount = glGetUniformLocation(bhProgram, "uParticleCount");
  locNodeCount     = glGetUniformLocation(bhProgram, "uNodeCount");
  locBigBodyCount  = glGetUniformLocation(bhProgram, "uBigBodyCount");
  locG             = glGetUniformLocation(bhProgram, "uG");
  locDt            = glGetUniformLocation(bhProgram, "uDt");
  locSoftening2    = glGetUniformLocation(bhProgram, "uSoftening2");
  locHaloVFlat     = glGetUniformLocation(bhProgram, "uHaloVFlat");
  locHaloRCore     = glGetUniformLocation(bhProgram, "uHaloRCore");
  locHaloCount     = glGetUniformLocation(bhProgram, "uHaloCount");
  locSelfHaloOwner     = glGetUniformLocation(bhProgram, "uSelfHaloOwner");
  locHaloMergeStrength = glGetUniformLocation(bhProgram, "uHaloMergeStrength");
  locTheta         = glGetUniformLocation(bhProgram, "uTheta");
  locFrameOffset   = glGetUniformLocation(bhProgram, "uFrameOffset");
  locBase          = glGetUniformLocation(bhProgram, "uBase");

  // Create SSBOs
  glGenBuffers(1, &particleSSBO);
  glGenBuffers(1, &treeSSBO);
  glGenBuffers(1, &bigBodySSBO);

  gpuInitialized = true;

  // Upload initial particle data
  uploadParticlesToGPU();
}

void CloudObject::destroyGPU() {
  if (!gpuInitialized) return;
  if (particleSSBO) { glDeleteBuffers(1, &particleSSBO); particleSSBO = 0; }
  if (treeSSBO)     { glDeleteBuffers(1, &treeSSBO);     treeSSBO = 0; }
  if (bigBodySSBO)  { glDeleteBuffers(1, &bigBodySSBO);  bigBodySSBO = 0; }
  if (bhProgram)    { glDeleteProgram(bhProgram);         bhProgram = 0; }
  gpuInitialized = false;
}

// ── Upload particles to GPU SSBO ────────────────────────────────────────────
void CloudObject::uploadParticlesToGPU() {
  const auto& particles = renderedObject.cloudParticles;
  int count = (int)particles.size();
  if (count <= 0) return;

  std::vector<GPUParticle> gpuData(count);
  for (int i = 0; i < count; i++) {
    // CLOUD-LOCAL positions: a float world position at universe scale
    // resolves to ~1e8 AU. The shader bridges to the shared sim frame via
    // uFrameOffset (differenced from doubles per dispatch).
    gpuData[i].px   = particles[i].position.x;
    gpuData[i].py   = particles[i].position.y;
    gpuData[i].pz   = particles[i].position.z;
    gpuData[i].mass = particles[i].mass;
    gpuData[i].vx   = particles[i].velocity.x;
    gpuData[i].vy   = particles[i].velocity.y;
    gpuData[i].vz   = particles[i].velocity.z;
    gpuData[i].pad  = 0.0f;
  }

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, particleSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER, count * (GLsizeiptr)sizeof(GPUParticle),
               gpuData.data(), GL_DYNAMIC_COPY);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

// ── Readback particles from GPU → CPU ───────────────────────────────────────
void CloudObject::readbackParticlesFromGPU() {
  PerfCpu perfScope("job: particle readback");
  auto& particles = renderedObject.cloudParticles;
  auto& mesh = renderedObject.UVObjectMeshBuffer;
  int count = (int)particles.size();
  if (count <= 0) return;

  glBindBuffer(GL_SHADER_STORAGE_BUFFER, particleSSBO);
  GPUParticle* mapped = (GPUParticle*)glMapBufferRange(
    GL_SHADER_STORAGE_BUFFER, 0, count * sizeof(GPUParticle), GL_MAP_READ_BIT);

  if (mapped) {
    for (int i = 0; i < count; i++) {
      // GPU stores cloud-local positions — no offset round-trip.
      particles[i].position.x = mapped[i].px;
      particles[i].position.y = mapped[i].py;
      particles[i].position.z = mapped[i].pz;
      particles[i].velocity.x = mapped[i].vx;
      particles[i].velocity.y = mapped[i].vy;
      particles[i].velocity.z = mapped[i].vz;

      // Update mesh buffer for rendering
      mesh[i*3]   = particles[i].position.x;
      mesh[i*3+1] = particles[i].position.y;
      mesh[i*3+2] = particles[i].position.z;
    }
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // No need to reset hasBeenRendered — renderCloud() always re-uploads
  // the buffer data via glBufferData. Resetting it would leak VAO/VBO
  // resources by re-calling setupRender() every frame.
  renderedObject.cloudGpuDirty = true;   // positions changed → VBO must re-upload
}

// ── Dispatch Barnes-Hut compute ─────────────────────────────────────────────
void CloudObject::dispatchBarnesHut(const std::vector<PhysicsObjectStructure>& bigBodies, float simSpeed) {
  const auto& particles = renderedObject.cloudParticles;
  int particleCount_ = (int)particles.size();
  if (particleCount_ <= 0) return;

  // 1. Readback current positions from GPU for octree building
  //    (On first frame after init, the data is already uploaded via uploadParticlesToGPU)
  //    We need world-space positions for the octree.
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, particleSSBO);
  std::vector<GPUParticle> gpuData(particleCount_);
  GPUParticle* mapped = (GPUParticle*)glMapBufferRange(
    GL_SHADER_STORAGE_BUFFER, 0, particleCount_ * (GLsizeiptr)sizeof(GPUParticle), GL_MAP_READ_BIT);
  if (mapped) {
    std::memcpy(gpuData.data(), mapped, particleCount_ * sizeof(GPUParticle));
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // Extract positions and masses for octree
  std::vector<vec3> positions(particleCount_);
  std::vector<float> masses(particleCount_);
  for (int i = 0; i < particleCount_; i++) {
    // gpuData is CLOUD-LOCAL; the whole single-cloud dispatch runs in the
    // cloud's own frame (uFrameOffset = 0), so the tree is local too.
    positions[i] = vec3{gpuData[i].px, gpuData[i].py, gpuData[i].pz};
    masses[i] = gpuData[i].mass;
  }

  // 2. Build octree on CPU (cloud-local frame)
  vec3 zeroOffset{0.0f, 0.0f, 0.0f};
  { PerfCpu perfScope("job: octree build");
    octree_.build(positions.data(), masses.data(), particleCount_, zeroOffset); }

  // 3. Upload octree to GPU
  const auto& nodes = octree_.nodes();
  int nodeCount_ = (int)nodes.size();
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, treeSSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER, nodeCount_ * (GLsizeiptr)sizeof(OctreeNodeGPU),
               nodes.data(), GL_DYNAMIC_DRAW);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // 4. Upload big bodies, converted into the cloud-local frame in double —
  //    the difference stays small even when both positions are ~1e15 AU.
  int bbCount = (int)bigBodies.size();
  std::vector<GPUBigBody> gpuBB(std::max(bbCount, 1)); // at least 1 to avoid zero-size buffer
  for (int i = 0; i < bbCount; i++) {
    gpuBB[i].px   = (float)(bigBodies[i].position.x - position.x);
    gpuBB[i].py   = (float)(bigBodies[i].position.y - position.y);
    gpuBB[i].pz   = (float)(bigBodies[i].position.z - position.z);
    gpuBB[i].mass = (float)bigBodies[i].mass;
  }
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, bigBodySSBO);
  glBufferData(GL_SHADER_STORAGE_BUFFER, std::max(bbCount, 1) * (GLsizeiptr)sizeof(GPUBigBody),
               gpuBB.data(), GL_DYNAMIC_DRAW);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

  // 5. Bind and dispatch
  glUseProgram(bhProgram);

  glUniform1i(locParticleCount, particleCount_);
  glUniform1i(locNodeCount, nodeCount_);
  glUniform1i(locBigBodyCount, bbCount);
  glUniform1f(locG, (float)units::kG);
  glUniform1f(locDt, (float)units::kDtYears * simSpeed);
  glUniform1f(locSoftening2, renderedObject.softening2());
  glUniform1f(locHaloVFlat, useDarkMatterHalo ? renderedObject.haloVFlat : 0.0f);
  glUniform1f(locHaloRCore, renderedObject.haloRCore);
  if (locHaloCount >= 0) glUniform1i(locHaloCount, 0);   // single-cloud: use the uniform halo
  if (locSelfHaloOwner >= 0) glUniform1i(locSelfHaloOwner, -1);
  if (locHaloMergeStrength >= 0) glUniform1f(locHaloMergeStrength, 1.0f);
  // Clamp the opening angle: above ~1.0 Barnes-Hut clusters stars onto the
  // octree's cubic cell grid (the "galaxy snaps to a grid" bug). Belt-and-braces
  // for any older project that still stores a large theta.
  glUniform1f(locTheta, barnesHutTheta < 1.0f ? barnesHutTheta : 1.0f);
  if (locFrameOffset >= 0) glUniform3f(locFrameOffset, 0.0f, 0.0f, 0.0f);  // sim frame = cloud frame

  // A valid (possibly empty) buffer must be bound at 5 even when uHaloCount is 0.
  if (s_sharedHaloSSBO == 0) {
    glGenBuffers(1, &s_sharedHaloSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_sharedHaloSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(GPUHalo), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
  }
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, particleSSBO);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, treeSSBO);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, bigBodySSBO);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, s_sharedHaloSSBO);

  int numGroups = (particleCount_ + 255) / 256;
  glDispatchCompute(numGroups, 1, 1);

  // Memory barrier so subsequent readback sees the updated data
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

  glUseProgram(0);

  // 6. Readback updated positions/velocities to CPU
  readbackParticlesFromGPU();
}

// ── Shared Barnes-Hut across all clouds ─────────────────────────────────────
unsigned int CloudObject::s_sharedTreeSSBO    = 0;
unsigned int CloudObject::s_sharedBigBodySSBO = 0;
unsigned int CloudObject::s_sharedHaloSSBO    = 0;
Octree       CloudObject::s_sharedOctree;

// Dispatch this cloud's particle buffer against a pre-built (shared) octree.
// Same as dispatchBarnesHut steps 5-6, but the tree + big bodies come from
// outside, so every cloud can be integrated against one combined tree.
void CloudObject::dispatchAgainstTree(unsigned int sharedTree, int nodeCount,
                                      unsigned int bbSSBO, int bbCount,
                                      unsigned int haloSSBO, int haloCount,
                                      int selfHaloOwner, float haloMergeStrength, float simSpeed,
                                      const dvec3& simOrigin,
                                      int base, int count, bool readback) {
  // SIMULATABLE particles: cloudParticleCount() counts GPU stars for chunked
  // starfields with no CPU particles — dispatching on that ran the compute
  // shader across a zero-storage SSBO.
  int particleCount_ = (int)renderedObject.cloudParticles.size();
  if (particleCount_ <= 0 || !gpuInitialized) return;

  glUseProgram(bhProgram);
  glUniform1i(locParticleCount, particleCount_);
  glUniform1i(locNodeCount, nodeCount);
  glUniform1i(locBigBodyCount, bbCount);
  glUniform1f(locG, (float)units::kG);
  glUniform1f(locDt, (float)units::kDtYears * simSpeed);
  glUniform1f(locSoftening2, renderedObject.softening2());
  // haloCount > 0 → use the per-cloud halo LIST (every cloud's halo, centred on
  // its own COM), so galaxies attract each other. 0 → the single-cloud uniform.
  // The halo is analytic and gated by the "dark matter halo" toggle. (DM
  // particles are disabled; the dmParticleCount guard stays as a safety belt.)
  const float analyticVFlat = (useDarkMatterHalo && renderedObject.dmParticleCount == 0)
                              ? renderedObject.haloVFlat : 0.0f;
  glUniform1f(locHaloVFlat, analyticVFlat);
  glUniform1f(locHaloRCore, renderedObject.haloRCore);
  if (locHaloCount >= 0) glUniform1i(locHaloCount, haloCount);
  if (locSelfHaloOwner >= 0) glUniform1i(locSelfHaloOwner, selfHaloOwner);
  if (locHaloMergeStrength >= 0) glUniform1f(locHaloMergeStrength, haloMergeStrength);
  // Clamp the opening angle: above ~1.0 Barnes-Hut clusters stars onto the
  // octree's cubic cell grid (the "galaxy snaps to a grid" bug). Belt-and-braces
  // for any older project that still stores a large theta.
  glUniform1f(locTheta, barnesHutTheta < 1.0f ? barnesHutTheta : 1.0f);
  if (locFrameOffset >= 0)
    glUniform3f(locFrameOffset, (float)(position.x - simOrigin.x),
                                (float)(position.y - simOrigin.y),
                                (float)(position.z - simOrigin.z));

  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, particleSSBO);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, sharedTree);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, bbSSBO);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, haloSSBO);

  // A part of the cloud (base, count), or all of it. Each particle reads the
  // tree and its own state and nothing else, so a step run in parts is the
  // same step.
  if (count < 0) { base = 0; count = particleCount_; }
  count = std::min(count, particleCount_ - base);
  if (count > 0) {
    if (locBase >= 0) glUniform1i(locBase, base);
    glDispatchCompute((count + 255) / 256, 1, 1);
    if (locBase >= 0) glUniform1i(locBase, 0);
  }
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  glUseProgram(0);

  if (readback) readbackParticlesFromGPU();
}

// Partition the simulating clouds into shared float frames. Two clouds share a
// frame while they sit within kFrameShareRadii of each other, measured in the
// LARGER one's radius — scale-free, so the rule means the same thing for a 3 AU
// formation and a 1e9 AU galaxy. 1000 radii is far past any real interaction
// and still leaves the frame's ULP ~1e-4 of a cloud radius.
// Connected components, so a chain of clouds stays in one frame; O(n^2) on a
// handful of simulating clouds.
static constexpr double kFrameShareRadii = 1000.0;

static std::vector<std::vector<size_t>> GroupCloudsByFrame(const std::vector<CloudObject*>& sim) {
  const size_t n = sim.size();
  std::vector<int> groupOf(n, -1);
  std::vector<std::vector<size_t>> out;
  auto reach = [&](size_t a, size_t b) {
    const double ra = (double)sim[a]->renderedObject.rmsRadius();
    const double rb = (double)sim[b]->renderedObject.rmsRadius();
    return kFrameShareRadii * std::max(ra, rb);
  };
  for (size_t seed = 0; seed < n; ++seed) {
    if (groupOf[seed] >= 0) continue;
    const int g = (int)out.size();
    groupOf[seed] = g;
    out.push_back({seed});
    for (size_t at = 0; at < out[g].size(); ++at) {       // grows as it absorbs
      const size_t a = out[g][at];
      for (size_t b = 0; b < n; ++b) {
        if (groupOf[b] >= 0) continue;
        const dvec3 d{sim[a]->position.x - sim[b]->position.x,
                      sim[a]->position.y - sim[b]->position.y,
                      sim[a]->position.z - sim[b]->position.z};
        if (std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z) < reach(a, b)) {
          groupOf[b] = g;
          out[g].push_back(b);
        }
      }
    }
  }
  return out;
}

// DYN_SUM=1: after every recorded step, the step's number and a sum over the
// cloud's positions. Two runs that took the same steps print the same lines,
// however the steps were spread over frames.
static void DynSum(const CloudObject& c, float simSpeed, const std::vector<PhysicsObjectStructure>& bodies) {
  static const bool on = std::getenv("DYN_SUM") != nullptr;
  if (!on) return;
  double sx = 0, sy = 0, sz = 0;
  for (const auto& p : c.renderedObject.particles()) { sx += p.position.x; sy += p.position.y; sz += p.position.z; }
  double bx = 0, bm = 0;
  for (const auto& b : bodies) { bx += b.position.x + b.position.y + b.position.z; bm += b.mass; }
  std::fprintf(stderr, "[dyn-sum] %s step %u  %.17g %.17g %.17g  dt %.9g soft2 %.9g bodies %zu %.17g %.17g\n", c.name.c_str(), c.timeframe, sx, sy, sz,
               (double)simSpeed, (double)c.renderedObject.softening2(), bodies.size(), bx, bm);
}

// ── Pacing ────────────────────────────────────────────────────────
// A step of a simulating cloud is a compute pass the whole frame waits for:
// 42 ms for 20 000 particles on the Renoir iGPU, 151 ms for 60 000, and Play
// asked for six of them a frame. The picture then ran at one frame a second
// and so did the camera. The step is not made faster here; it is given a
// share of each frame (SIM_BUDGET=<ms>, default 16; 0 = as it was):
//  - steps that fit are taken as many as fit, at least one;
//  - a step that does not fit is run a part of the cloud at a time, one part
//    a frame, against the tree built when it began. Each particle reads the
//    tree and its own state only, so the step is the same step. Everything
//    else in the scene takes that step on the frame the last part runs, so
//    planets and clouds stay on the same frame of the recording.
// The simulation then runs as fast as its share allows and the view stays
// smooth. What is drawn is the last finished step: a part-done step is never
// read back.
namespace {
struct SimPace {
  double budgetMs  = -1.0;
  double costSubMs = 0.0;      // one sub-step of every simulating cloud, measured
  size_t costKey   = 0;        // the particle total that was measured for
  int    K = 1, Mframe = 1, units = 0, unit = -1;   // unit -1: no step under way
  bool   run = false;          // this frame runs a part
  std::vector<CloudObject*> clouds;
  std::vector<unsigned int> timeframes;
  float  simSpeed = 0.0f;
  int    nodeCount = 0, haloCount = 0;
  dvec3  frameOrigin{0, 0, 0};
} gPace;
double paceNow() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void paceMeasured(double ms) { if (!std::isfinite(ms) || ms < 0.0) return; gPace.costSubMs = (gPace.costSubMs > 0.0) ? 0.7 * gPace.costSubMs + 0.3 * ms : ms; }
}

int CloudObject::PaceSim(std::vector<std::unique_ptr<CloudObject>>& clouds, Renderer& renderer,
                         int wanted, bool allow)
{
  SimPace& p = gPace;
  if (p.budgetMs < 0.0) { const char* e = std::getenv("SIM_BUDGET"); p.budgetMs = e ? std::max(0.0, std::atof(e)) : 16.0; }
  p.run = false;
  std::vector<CloudObject*> sim;
  bool   fresh = true;
  size_t n = 0;
  int    M = 1;
  for (auto& up : clouds) {
    CloudObject* c = up.get();
    if (!c || c->computeMethod != CloudComputeMethod::BarnesHutGPU || !c->simulatePhysics) continue;
    if (renderer.CloudHeld(c) || c->dynRigid || c->dynStill) continue;
    sim.push_back(c);
    n += c->renderedObject.cloudParticles.size();
    if (c->frameStore && c->timeframe < (unsigned int)c->frameStore->totalFrames()) fresh = false;   // replaying: no compute
    M = std::max(M, std::max(1, c->dynSubsteps));
  }
  // A step given up part way: the particles on the GPU are part moved, the
  // ones here are not. Put these back.
  auto giveUp = [&]{
    if (p.unit > 0)
      for (CloudObject* c : p.clouds)
        for (auto& up : clouds)
          if (up.get() == c && c->gpuInitialized) { c->uploadParticlesToGPU(); break; }
    p.unit = -1;
  };
  const bool live = allow && p.budgetMs > 0.0 && !renderer.paused && renderer.playingForward && !sim.empty() && fresh;
  if (!live) { giveUp(); return wanted; }
  if (n != p.costKey) { p.costSubMs = 0.0; p.costKey = n; }
  if (p.unit >= 0) {
    bool same = (p.clouds == sim) && p.simSpeed == renderer.simSpeed;
    for (size_t k = 0; same && k < sim.size(); ++k) same = (p.timeframes[k] == sim[k]->timeframe);
    if (same) { p.run = true; return (p.unit == p.units - 1) ? 1 : 0; }
    giveUp();
  }
  if (wanted <= 0) return wanted;
  static const int forceK = []{ const char* e = std::getenv("SIM_SLICES"); return e ? std::atoi(e) : 0; }();   // a set number of parts, for a test
  // While the camera moves the view comes first: the simulation gets a
  // smaller share of the frame (SIM_BUDGET_MOVE ms, default 5; 0 = the same
  // share as with the camera still), so it advances more slowly while you fly
  // and the flight stays smooth.
  static const double moveMs = []{ const char* e = std::getenv("SIM_BUDGET_MOVE"); return e ? std::max(0.0, std::atof(e)) : 5.0; }();
  const double budget = (renderer.camMoving && moveMs > 0.0) ? std::min(p.budgetMs, moveMs) : p.budgetMs;
  if (forceK <= 0) {
    if (p.costSubMs <= 0.0) return 1;                          // not timed yet: one step, and it is timed
    const double step = p.costSubMs * (double)M;
    if (step <= budget) return std::clamp((int)(budget / step), 1, wanted);
  }
  if (GroupCloudsByFrame(sim).size() != 1) return 1;           // parts need one tree kept between frames
  p.K      = (forceK > 0) ? forceK : std::clamp((int)std::ceil(p.costSubMs / budget), 1, 64);
  p.Mframe = M;
  p.units  = M * p.K;
  p.unit   = 0;
  p.clouds = sim;
  p.timeframes.clear();
  for (CloudObject* c : sim) p.timeframes.push_back(c->timeframe);
  p.simSpeed = renderer.simSpeed;
  p.run = true;
  return (p.units == 1) ? 1 : 0;
}

void CloudObject::SimulateSharedForward(
    std::vector<std::unique_ptr<CloudObject>>& clouds,
    const std::vector<PhysicsObjectStructure>& bigBodies,
    Renderer& renderer)
{
  if (renderer.paused || !renderer.playingForward) return;
  int steps = renderer.framesThisTick;
  bool part = gPace.run && gPace.unit >= 0;
  if (steps <= 0 && !part) return;

  // Eligible = GPU Barnes-Hut clouds that are gravity-simulated. (CPU clouds and
  // keyframed clouds are handled independently in their own Update.)
  std::vector<CloudObject*> sim;
  for (auto& up : clouds) {
    CloudObject* c = up.get();
    if (c->computeMethod != CloudComputeMethod::BarnesHutGPU) continue;
    if (!c->simulatePhysics) continue;
    // Play in a galaxy's take-in view is about that galaxy alone. (It also keeps
    // one cloud in this shared frame: two far apart do not fit in it.)
    if (renderer.CloudHeld(c)) continue;
    if (c->dynRigid) continue;   // unresolved at this step: transported as one body instead
    if (c->dynStill) continue;   // far too slow to see at this step: left alone
    // Dark matter is the ANALYTIC halo (see dispatch + the halo list), not
    // particles: a particle DM halo NaN'd at galaxy scale and poisoned the whole
    // shared octree. Strip any stale DM from an older session.
    if (c->renderedObject.dmParticleCount > 0) c->stripDarkMatter();
    if (!c->gpuInitialized) c->initGPU();
    if (!c->gpuInitialized) continue;   // init failed → Update() runs CPU fallback
    c->renderedObject.coordinates = c->position;
    c->ensureFrameStore();
    sim.push_back(c);
  }
  if (sim.empty()) return;

  if (s_sharedBigBodySSBO == 0) glGenBuffers(1, &s_sharedBigBodySSBO);
  if (s_sharedTreeSSBO == 0) glGenBuffers(1, &s_sharedTreeSSBO);
  if (s_sharedHaloSSBO == 0) glGenBuffers(1, &s_sharedHaloSSBO);
  const int bbCount = (int)bigBodies.size();

  // Each cloud's centre of mass in its OWN local coordinates, in double.
  // Kept frame-independent so every sim frame below can place every halo
  // exactly, however far away that halo's cloud is.
  std::vector<dvec3>  comLocal;
  std::vector<bool>   comOk;
  std::vector<double> comMass;
  auto measureCom = [&]{
    comLocal.assign(sim.size(), dvec3{0,0,0});
    comOk.assign(sim.size(), false);
    comMass.assign(sim.size(), 0.0);
    for (size_t ci = 0; ci < sim.size(); ++ci) {
      const auto& ps = sim[ci]->renderedObject.cloudParticles;
      double mx = 0, my = 0, mz = 0, mt = 0;
      for (const auto& p : ps) {
        mx += (double)p.position.x * (double)p.mass;
        my += (double)p.position.y * (double)p.mass;
        mz += (double)p.position.z * (double)p.mass;
        mt += (double)p.mass;
      }
      if (mt > 0.0) { comLocal[ci] = dvec3{mx/mt, my/mt, mz/mt}; comOk[ci] = true; }
      comMass[ci] = mt;
    }
  };
  // Whether the stars' pull on each other is worth working out. It is the
  // tree walk, and the tree walk is nearly all a step costs: 147 of the 151 ms
  // for 60 000 stars. In a galaxy held by its halo it is also nothing: the
  // Milky Way's stars together pull 4e-7 as hard as its halo does. So a sim
  // frame whose clouds are all under a ten-thousandth takes no tree, which is
  // what the CPU path has always done. A cloud with no halo, or one whose own
  // mass counts (a virialized formation), keeps it. SIM_TREE=1 = always.
  auto needsTree = [&](const std::vector<size_t>& frame) {
    static const bool always = []{ const char* e = std::getenv("SIM_TREE"); return e && std::atoi(e) != 0; }();
    if (always) return true;
    for (size_t k : frame) {
      const CloudObject&    c  = *sim[k];
      const RenderedObject& ro = c.renderedObject;
      if (!c.useDarkMatterHalo || ro.dmParticleCount != 0 || !(ro.haloVFlat > 0.0f)) return true;
      const double R  = (double)ro.rmsRadius();
      if (!(R > 0.0)) return true;
      const double vc = (double)ro.haloVFlat * R / (R + (double)ro.haloRCore);
      if (!(units::kG * comMass[k] < 1e-4 * R * vc * vc)) return true;
    }
    return false;
  };
  // One sim frame made ready for a (sub-)step: its big bodies, the halo list
  // and the tree over its clouds' particles as they stand, on the GPU.
  auto prepareFrame = [&](const std::vector<size_t>& frame, dvec3& frameOrigin, int& nodeCount, int& haloCount) -> bool {
    // The frame's origin is its first cloud, so that cloud keeps a zero
    // offset and a lone cloud is bit-for-bit what it was before grouping.
    frameOrigin = sim[frame[0]]->position;

    const bool tree = needsTree(frame);
    std::vector<vec3>  allPos;
    std::vector<float> allMass;
    size_t have = 0;
    for (size_t k : frame) have += sim[k]->renderedObject.cloudParticles.size();
    if (have == 0) return false;
    if (tree) {
      for (size_t ci : frame) {
        CloudObject* c = sim[ci];
        const auto& ps = c->renderedObject.cloudParticles;
        allPos.reserve(allPos.size() + ps.size());
        allMass.reserve(allMass.size() + ps.size());
        // Cloud origin relative to THIS frame, differenced in DOUBLE once —
        // the per-particle add then stays small-float + small-float.
        const vec3 off{(float)(c->position.x - frameOrigin.x),
                       (float)(c->position.y - frameOrigin.y),
                       (float)(c->position.z - frameOrigin.z)};
        for (const auto& p : ps) {
          allPos.push_back(vec3{p.position.x + off.x, p.position.y + off.y, p.position.z + off.z});
          allMass.push_back(p.mass);
        }
      }
    }

    // Big bodies, in this frame. Differenced in double per frame rather
    // than uploaded once globally: a body near a distant cloud is the whole
    // point, and in one shared frame its separation cancelled to noise.
    {
      std::vector<GPUBigBody> gpuBB(std::max(bbCount, 1));
      for (int i = 0; i < bbCount; ++i) {
        gpuBB[i].px   = (float)(bigBodies[i].position.x - frameOrigin.x);
        gpuBB[i].py   = (float)(bigBodies[i].position.y - frameOrigin.y);
        gpuBB[i].pz   = (float)(bigBodies[i].position.z - frameOrigin.z);
        gpuBB[i].mass = (float)bigBodies[i].mass;
      }
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_sharedBigBodySSBO);
      glBufferData(GL_SHADER_STORAGE_BUFFER,
                   std::max(bbCount, 1) * (GLsizeiptr)sizeof(GPUBigBody),
                   gpuBB.data(), GL_DYNAMIC_DRAW);
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }

    // Halo list: EVERY simulating cloud's halo, not just this frame's,
    // centred on its LIVE centre of mass and placed in this frame by a
    // double difference. The halo pulls with a 1/d falloff and the merge
    // boost is built on distant galaxies falling together, so splitting the
    // frames must not split the halos. Only built for 2+ clouds — a single
    // cloud keeps the uniform path, identical to before.
    haloCount = 0;
    if (sim.size() >= 2) {
      std::vector<GPUHalo> halos;
      halos.reserve(sim.size());
      for (size_t ci = 0; ci < sim.size(); ++ci) {
        const float vf = sim[ci]->renderedObject.haloVFlat;
        // Only clouds with the halo toggle on contribute (and never a stale
        // DM-particle cloud).
        if (!sim[ci]->useDarkMatterHalo) continue;
        if (sim[ci]->renderedObject.dmParticleCount > 0) continue;
        if (!(vf > 0.0f) || !comOk[ci]) continue;
        GPUHalo h{};
        h.cx = (float)((sim[ci]->position.x - frameOrigin.x) + comLocal[ci].x);
        h.cy = (float)((sim[ci]->position.y - frameOrigin.y) + comLocal[ci].y);
        h.cz = (float)((sim[ci]->position.z - frameOrigin.z) + comLocal[ci].z);
        h.vFlat = vf;
        h.rCore = sim[ci]->renderedObject.haloRCore;
        h.pad0  = (float)ci;   // owner id: the cloud this halo belongs to
        halos.push_back(h);
      }
      haloCount = (int)halos.size();
      if (haloCount > 0) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_sharedHaloSSBO);
        glBufferData(GL_SHADER_STORAGE_BUFFER, haloCount * (GLsizeiptr)sizeof(GPUHalo),
                     halos.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
      }
    }

    if (!tree) {
      // No tree: the shader walks nothing at a node count of 0. The buffer it
      // is bound to only has to exist.
      static bool made = false;
      if (!made) {
        const OctreeNodeGPU none{};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_sharedTreeSSBO);
        glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)sizeof(OctreeNodeGPU), &none, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        made = true;
      }
      nodeCount = 0;
      return true;
    }
    vec3 zeroOffset{0.0f, 0.0f, 0.0f};
    { PerfCpu perfScope("job: octree build");
      s_sharedOctree.build(allPos.data(), allMass.data(), (int)allPos.size(), zeroOffset); }

    const auto& nodes = s_sharedOctree.nodes();
    nodeCount = (int)nodes.size();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_sharedTreeSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER, nodeCount * (GLsizeiptr)sizeof(OctreeNodeGPU),
                 nodes.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return true;
  };

  // A step run a part at a time (see the pacing notes above): this frame's part.
  if (part) {
    SimPace& p = gPace;
    if (p.clouds != sim) {                       // the set changed under it: drop the step
      if (p.unit > 0) for (CloudObject* c : sim) c->uploadParticlesToGPU();
      p.unit = -1; part = false;
      if (steps <= 0) return;
    }
  }
  if (part) {
    SimPace& p = gPace;
    std::vector<size_t> frame(sim.size());
    for (size_t i = 0; i < frame.size(); ++i) frame[i] = i;
    const int   slice = p.unit % p.K;
    const bool  last  = (slice == p.K - 1);
    const float subSpeedP = renderer.simSpeed / (float)p.Mframe;
    if (p.unit == 0)
      for (CloudObject* c : sim)
        if (c->frameStore && c->frameStore->totalFrames() == 0)
          c->initialSnaps = c->renderedObject.getParticleSnapshots();
    if (slice == 0) {
      measureCom();
      if (!prepareFrame(frame, p.frameOrigin, p.nodeCount, p.haloCount)) { p.unit = -1; return; }
    }
    double t0 = 0.0;
    if (last) { glFinish(); t0 = paceNow(); }    // the last part is read back, so it can be timed
    long long ran = 0, all = 0;
    for (size_t k : frame) {
      const long long np = (long long)sim[k]->renderedObject.cloudParticles.size();
      const int b0 = (int)(np * slice / p.K) & ~255;
      const int b1 = last ? (int)np : ((int)(np * (slice + 1) / p.K) & ~255);
      sim[k]->dispatchAgainstTree(s_sharedTreeSSBO, p.nodeCount, s_sharedBigBodySSBO, bbCount,
                                  s_sharedHaloSSBO, p.haloCount, (int)k, renderer.haloMergeStrength,
                                  subSpeedP, p.frameOrigin, b0, std::max(0, b1 - b0), last);
      ran += std::max(0, b1 - b0); all += np;
    }
    if (last && ran > 0) paceMeasured((paceNow() - t0) * (double)all / (double)ran);
    if (p.unit == p.units - 1) {
      for (size_t k = 0; k < sim.size(); ++k) {
        if (sim[k]->frameStore) {
          auto snaps = sim[k]->renderedObject.getParticleSnapshots();
          if (!snaps.empty()) sim[k]->frameStore->push(snaps.data());
        }
        sim[k]->simDirty = true;
        sim[k]->playedStepYears = units::kDtYears * (double)renderer.simSpeed;
        sim[k]->timeframe++;
        DynSum(*sim[k], renderer.simSpeed, bigBodies);
      }
      p.unit = -1;
    } else {
      ++p.unit;
    }
    return;
  }

  // Replay any already-recorded frames (no forces), then record how many fresh
  // steps each cloud still needs this tick. In the common case all clouds share
  // the same recording length, so these are equal.
  std::vector<int> remaining(sim.size(), steps);
  for (size_t k = 0; k < sim.size(); ++k) {
    CloudObject* c = sim[k];
    if (c->frameStore && c->frameStore->totalFrames() == 0)
      c->initialSnaps = c->renderedObject.getParticleSnapshots();
    unsigned int total = c->frameStore ? (unsigned int)c->frameStore->totalFrames() : 0u;
    if (c->timeframe < total) {
      unsigned int jump = std::min((unsigned int)steps, total - c->timeframe);
      const void* rec = c->frameStore->get(c->timeframe + jump - 1);
      if (rec) restoreFromRecord(rec, (int)c->renderedObject.cloudParticles.size(), c->renderedObject);
      c->uploadParticlesToGPU();
      c->timeframe += jump;
      remaining[k] = steps - (int)jump;
    }
  }

  int maxRem = 0;
  for (int r : remaining) maxRem = std::max(maxRem, r);
  if (maxRem <= 0) return;

  // Sim FRAMES: clouds that are close enough share one float frame; clouds that
  // are far apart get their own. A float frame spans about seven usable decades
  // and this scene spans fifteen, so anchoring everything on sim[0] destroyed
  // any cloud far from it all at once — its tree coordinates quantised to the
  // frame's ULP (268e6 AU at 2.5e15, against a galaxy radius of 1e9), its halo
  // centre moved with them, its big-body separations cancelled, and
  // `pos += vel*dt` fell below the representable step so it froze solid while
  // its velocities ran away to 1000 AU/yr.
  //
  // Grouping is by a MULTIPLE OF CLOUD RADIUS, so the rule reads the same for a
  // 3 AU formation and a 1e9 AU galaxy. What separate groups give up is
  // star-on-star gravity between them, which is the right thing to lose: a halo
  // outweighs its stars by ~1e6, and halos stay global below.
  // rmsRadius() is 0 until the first renderCloud has measured it — that makes
  // reach 0, i.e. every cloud its own frame, which is the safe direction.
  const std::vector<std::vector<size_t>> frames = GroupCloudsByFrame(sim);
  if (std::getenv("DYN_DEBUG")) {
    // Per-cloud physics inputs, every 10 recorded frames: the numbers that
    // decide whether a cloud holds together. softening2 is derived from
    // cloudRmsRadius, which is measured on the RENDER path.
    static int dbgTick = 0;
    if ((dbgTick++ % 10) == 0) {
      for (size_t k = 0; k < sim.size(); ++k) {
        const auto& ro = sim[k]->renderedObject;
        double r2 = 0; size_t n = 0;
        for (const auto& p : ro.particles()) {
          r2 += (double)p.position.x*p.position.x + (double)p.position.y*p.position.y
              + (double)p.position.z*p.position.z; ++n;
        }
        const double trueRms = n ? std::sqrt(r2/(double)n) : 0.0;
        const unsigned int tot = sim[k]->frameStore
                                 ? (unsigned int)sim[k]->frameStore->totalFrames() : 0u;
        const bool replaying = sim[k]->timeframe < tot;
        std::cerr << "[dyn] t" << dbgTick << " "
                  << (sim[k]->name.empty() ? "cloud" : sim[k]->name) << "[" << k << "]"
                  << (replaying ? "  REPLAYING-NOT-SIMULATED" : "  simulating")
                  << "  timeframe " << sim[k]->timeframe << "/" << tot
                  << "  N " << n
                  << "  rms " << ro.rmsRadius()
                  << "  trueRms " << trueRms
                  << "  soft2 " << ro.softening2()
                  << "  theta " << sim[k]->barnesHutTheta << "\n";
      }
    }
  }
  if (std::getenv("DYN_DEBUG_GROUPS")) {
    static size_t lastFrames = SIZE_MAX, lastSim = SIZE_MAX;
    if (frames.size() != lastFrames || sim.size() != lastSim) {
      lastFrames = frames.size(); lastSim = sim.size();
      std::cerr << "[dyn] " << sim.size() << " simulating clouds in " << frames.size()
                << " sim frame(s):";
      for (const auto& f : frames) {
        std::cerr << " {";
        for (size_t i = 0; i < f.size(); ++i)
          std::cerr << (i ? "," : "") << (sim[f[i]]->name.empty() ? "cloud" : sim[f[i]]->name);
        std::cerr << "}";
      }
      std::cerr << "\n";
    }
  }

  // Sub-steps for THIS tick: the finest any still-simulating cloud needs (see
  // dynamics.h). A collapsing cloud shortens its own dynamical time under the
  // fixed step, so it integrates its internal orbits at dt/Mframe to stay
  // resolved rather than freezing. With every cloud resolved Mframe is 1 and
  // this is bit-identical to the plain one-step-per-frame path.
  int Mframe = 1;
  for (size_t k = 0; k < sim.size(); ++k)
    if (remaining[k] > 0) Mframe = std::max(Mframe, std::max(1, sim[k]->dynSubsteps));
  const float subSpeed = renderer.simSpeed / (float)Mframe;

  // One recorded frame per s; within it, Mframe sub-steps each rebuild every
  // frame's octree over its clouds' current particles so cross-cloud gravity
  // stays in sync as they move.
  const bool timeIt = gPace.budgetMs > 0.0;
  double paceT0 = 0.0;
  if (timeIt) { glFinish(); paceT0 = paceNow(); }
  for (int s = 0; s < maxRem; ++s) {
    for (int sub = 0; sub < Mframe; ++sub) {
      measureCom();

      for (const auto& frame : frames) {
        dvec3 frameOrigin{0, 0, 0};
        int   nodeCount = 0, haloCount = 0;
        if (!prepareFrame(frame, frameOrigin, nodeCount, haloCount)) continue;

        for (size_t k : frame) {
          if (s >= remaining[k]) continue;   // this cloud already finished its steps
          sim[k]->dispatchAgainstTree(s_sharedTreeSSBO, nodeCount,
                                      s_sharedBigBodySSBO, bbCount,
                                      s_sharedHaloSSBO, haloCount,
                                      (int)k, renderer.haloMergeStrength, subSpeed,
                                      frameOrigin);
        }
      }
    }

    // Record ONE frame per s, after its sub-steps have advanced a full step.
    for (size_t k = 0; k < sim.size(); ++k) {
      if (s >= remaining[k]) continue;
      if (sim[k]->frameStore) {
        auto snaps = sim[k]->renderedObject.getParticleSnapshots();
        // Guard: pushing an empty snapshot vector memcpy'd from nullptr.
        if (!snaps.empty()) sim[k]->frameStore->push(snaps.data());
      }
      sim[k]->simDirty = true;
      sim[k]->playedStepYears = units::kDtYears * (double)renderer.simSpeed;
      sim[k]->timeframe++;
      DynSum(*sim[k], renderer.simSpeed, bigBodies);
    }
  }
  if (timeIt && maxRem > 0) paceMeasured((paceNow() - paceT0) / (double)(maxRem * Mframe));   // all replay: nothing was stepped
}

// Remove the dark-matter tail (physics turned off / rebuilding chunks). The DM
// is regenerated from the halo params next time the cloud simulates.
void CloudObject::stripDarkMatter() {
  RenderedObject& ro = renderedObject;
  if (ro.dmParticleCount <= 0) return;
  const int nStars = std::max(0, ro.starCount());
  ro.cloudParticles.resize(nStars);
  if ((int)ro.UVObjectMeshBuffer.size() > nStars * 3)
    ro.UVObjectMeshBuffer.resize((size_t)nStars * 3);
  ro.dmParticleCount = 0;
  ro.dmSoftening2 = 0.0f;
  ro.bufferSize = nStars;
  ro.cloudGpuDirty = true;
  ro.hashDirty = true;
  if (gpuInitialized) uploadParticlesToGPU();
}

// ── Promote a chunk-rendered galaxy to real particles ───────────────────────
// The galaxy's generator already produces rotation-curve velocities (the UI
// procedural-galaxy path has simulated with them all along); the universe path
// simply never asked for them. After this the cloud IS a hand-made-style
// particle cloud: physics, picking, RT and rim lighting all work on it.
// If particles already exist (a demoted, previously-simulated galaxy) they are
// the object's identity and are reused — regenerating would erase the result.
// ── Galaxy preparation ────────────────────────────────────────────
// Making a galaxy real was 12 to 16 ms of generating its stars and 25 to 31 ms
// of working out each star's identity on its first draw, all inside one
// frame. Both come from the recipe and the star count alone, so they are done
// on another thread and the galaxy stays a stand-in until they are ready
// (two or three frames). A few are kept at a time; one nobody asks for is the
// first to make room.
namespace {
struct GalaxyPrepData {
  std::vector<CloudParticle>   pts;
  std::vector<float>           uv, rim;       // the positions as the draw holds them, and the rim bake of them
  RenderedObject::IdentityPrep id;
};
struct GalaxyPrepSlot {
  const CloudObject* owner = nullptr;
  GalaxyDesc desc;
  int        count = 0;
  long       asked = 0;
  std::future<GalaxyPrepData> job;
};
bool sameRecipe(const GalaxyDesc& a, const GalaxyDesc& b) {
  return a.seed == b.seed && a.radius == b.radius && a.type == b.type && a.arms == b.arms &&
         a.inclination == b.inclination && a.roll == b.roll &&
         std::memcmp(&a.shape, &b.shape, sizeof(GalaxyShape)) == 0;
}
static_assert(std::is_trivially_copyable<GalaxyDesc>::value, "sameRecipe compares bytes");
constexpr size_t kGalaxyPreps = 4;
std::vector<GalaxyPrepSlot> gGalaxyPreps;
long gGalaxyPrepTick = 0;
GalaxyPrepData prepareGalaxy(GalaxyDesc d, int count) {
  GalaxyPrepData out;
  std::vector<vec3> pos, vel;
  GenerateGalaxyStars(d, count, pos, &vel);
  out.pts.reserve(pos.size());
  for (size_t i = 0; i < pos.size(); ++i)
    out.pts.push_back(CloudParticle{pos[i], vel[i], vec3{0,0,0}, 1.0f});
  if (!out.pts.empty()) RenderedObject::PrepareIdentity(out.pts, out.id);
  out.uv.reserve(out.pts.size() * 3);
  for (const CloudParticle& p : out.pts) { out.uv.push_back(p.position.x); out.uv.push_back(p.position.y); out.uv.push_back(p.position.z); }
  if (out.pts.size() >= 16) RenderedObject::RimTargets(out.uv, out.rim);
  return out;
}
bool prepDone(GalaxyPrepSlot& s) {
  return s.job.valid() && s.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
}
bool CloudObject::sGalaxyPrepAsync = true;

bool CloudObject::GalaxyPrepReady(const CloudObject& c) {
  const RenderedObject& ro = c.renderedObject;
  if (!sGalaxyPrepAsync || !ro.isGalaxy || !ro.cloudParticles.empty()) return true;
  const int count = std::max(ro.galaxyFullStars, 1);
  ++gGalaxyPrepTick;
  for (GalaxyPrepSlot& s : gGalaxyPreps) {
    if (s.owner != &c) continue;
    if (s.count == count && sameRecipe(s.desc, ro.galaxyDesc)) { s.asked = gGalaxyPrepTick; return prepDone(s); }
    if (!prepDone(s)) return false;            // an old recipe's work, still going: wait it out
    s.job = std::future<GalaxyPrepData>();
    s.owner = nullptr;
  }
  GalaxyPrepSlot* use = nullptr;
  for (GalaxyPrepSlot& s : gGalaxyPreps) if (!s.owner) { use = &s; break; }
  if (!use && gGalaxyPreps.size() < kGalaxyPreps) { gGalaxyPreps.emplace_back(); use = &gGalaxyPreps.back(); }
  if (!use) {                                  // full: the finished one asked for longest ago goes
    for (GalaxyPrepSlot& s : gGalaxyPreps)
      if (prepDone(s) && s.asked + 8 < gGalaxyPrepTick && (!use || s.asked < use->asked)) use = &s;
    if (!use) return false;
  }
  use->owner = &c; use->count = count; use->asked = gGalaxyPrepTick;
  std::memcpy(&use->desc, &ro.galaxyDesc, sizeof(GalaxyDesc));   // sameRecipe compares the shape byte for byte
  use->job = std::async(std::launch::async, prepareGalaxy, ro.galaxyDesc, count);
  static const bool dbg = std::getenv("PREP_DEBUG") != nullptr;
  if (dbg) std::fprintf(stderr, "[prep] start %s (%d stars), %zu kept\n", c.name.c_str(), count, gGalaxyPreps.size());
  return false;
}

void CloudObject::materializeGalaxy() {
  PerfCpu perfScope("job: make galaxy real");
  RenderedObject& ro = renderedObject;
  if (ro.cloudParticles.empty()) {
    GalaxyPrepData prep;
    bool have = false;
    for (GalaxyPrepSlot& s : gGalaxyPreps) {
      if (s.owner != this) continue;
      if (s.count == std::max(ro.galaxyFullStars, 1) && sameRecipe(s.desc, ro.galaxyDesc) && s.job.valid()) {
        prep = s.job.get();                    // ready, or waited for: the caller could not wait
        have = true;
      }
      if (!s.job.valid() || prepDone(s)) { s.job = std::future<GalaxyPrepData>(); s.owner = nullptr; }
      break;
    }
    if (!have) prep = prepareGalaxy(ro.galaxyDesc, std::max(ro.galaxyFullStars, 1));
    if (std::getenv("PREP_DEBUG")) std::fprintf(stderr, "[prep] %s made real, %s\n", name.c_str(), have ? "from the worker" : "made here");
    if (prep.pts.empty()) { simulatePhysics = false; return; }
    ro.preparedRim = std::move(prep.rim);
    ro.LoadCloudPrepared(std::move(prep.pts), std::move(prep.uv));
    ro.prepared = std::move(prep.id);
  } else {
    ro.cloudGpuDirty = true;
  }
  // Deterministic switch to the float-particle layout: drop the int16 chunk
  // VAO/VBO and let setupRender rebuild everything (rim VBO, SSBOs, uniform
  // cache) exactly as for a hand-made cloud.
  ro.releaseCloudGlObjects();
  ro.isStarfield = false;
  ro.starChunks.clear();
  ro.starBudgetOverride = 0;
  // The recipe's own rotation curve IS the halo: every star it placed at
  // v_c(r) is then in equilibrium by construction.
  ro.haloVFlat = ro.galaxyDesc.shape.vFlat;
  ro.haloRCore = ro.galaxyDesc.shape.rCoreFrac * ro.galaxyDesc.radius;
  haloResolved = true;
  demoteToChunks = true;   // physics off later -> rebuild chunks from the data
  if (gpuInitialized) uploadParticlesToGPU();
  std::cout << "[universe] " << (name.empty() ? "cloud" : name) << " promoted to "
            << ro.cloudParticles.size() << " particles\n";
}

// ── Dust once the stars have moved ────────────────────────────────
// Every dust value is a label a star was given on the first frame of a
// simulation and carries from then on. The stars of a patch or a lane do not
// stay together: a rotating cloud draws them out along the rotation (the Milky
// Way: threefold in 90 Myr at the Sun, in 18 Myr at 5 kly), a collision draws
// them into tails, and stars with motion of their own (a bulge's) simply go
// their separate ways. The puffs are round and a set size, so stars drawn
// apart stop overlapping and a lane ends as a row of balls.
//
// Renewing the pattern was built twice and both made dust appear and
// disappear: read where each star is now, a star crossing a patch turns its
// puff on and off (3 s of play, inside the pattern's rotation); renewed in two
// alternating copies, each star's dust swings between two unrelated readings.
// Taking the patches away as they came apart left the galaxy bare.
//
// So the labels stay, and the PUFF follows what happened to its stars. For
// each star, the stars that stood around it at the freeze (twelve, from
// within one patch) are found once. From where they are now, the best single
// stretch-and-turn that takes the old arrangement to the new one is fitted
// (least squares, 3x3), and:
//  - its longest direction, and how much longer than the rest, is how the
//    neighbourhood was drawn out: the puff is drawn out the same way (up to
//    DUST_LONG, 2.5) and thinned in depth by as much, so the row of balls is
//    a lane again, with the same dust;
//  - what the fit leaves over is how SCATTERED the neighbours are: the puff
//    of a patch is drawn wider (up to DUST_WIDE, 1.8) and fainter, and a lane
//    along an arm is let go on such a star.
// Nothing here knows about rotation or galaxies: a cloud that does not turn
// measures no stretch, a tidal tail measures one along the tail.
//
// Also, the lane along an arm is a measure of the stars around
// (buildFrozenIdentity), so it is measured again of the stars as they stand
// and added to the one the stars carry.
//
// All of it comes as two measurements (the ANCHORS) a few Myr apart, each
// taken again while its share of the blend is zero. They are of the same
// stars a moment apart and nearly equal, so the blend is a drift, not a swing.
// A direction is kept against the star's own place (out, round, up about the
// cloud's axis), so between measurements it turns with the star. The anchors
// are a function of the FRAME (positions come from the recording), so
// scrubbing shows what playing showed. Who a star is (colour, brightness)
// stays frozen. An unstepped cloud, and the frame the identities froze on,
// take the frozen path exactly. DUST_LIVE=0 = off (the labels alone).
static const int kDustNbr = 12;

void CloudObject::measureDustPull(const std::vector<CloudParticle>& pts, int k) {
  RenderedObject& ro = renderedObject;
  const size_t n = ro.cloudParticles.size();
  std::vector<float>& buf = ro.anchorBuf[k];
  anchorRho[k].assign(n, 0);
  for (size_t i = 0; i < n; ++i) buf[i*4] = buf[i*4+1] = buf[i*4+2] = 0.0f;
  if (pts.size() != n || dustRest.size() != n * 3 || dustNbr.size() != dustCount * kDustNbr) return;
  const double ax[3] = {ro.weaveAxis[0], ro.weaveAxis[1], ro.weaveAxis[2]};
  const std::vector<float>& other = ro.anchorBuf[1 - k];
  const double longMax = std::max(0.0, (double)ro.dustLong - 1.0);
  for (size_t i = 0; i < dustCount; ++i) {
    const uint32_t* nb = &dustNbr[i * kDustNbr];
    if (nb[0] == ~0u) continue;
    double A[3][3] = {{0,0,0},{0,0,0},{0,0,0}}, B[3][3] = {{0,0,0},{0,0,0},{0,0,0}};
    double dX[kDustNbr][3], dx[kDustNbr][3]; int m = 0;
    const double xi[3] = {pts[i].position.x, pts[i].position.y, pts[i].position.z};
    for (int j = 0; j < kDustNbr && nb[j] != ~0u; ++j, ++m) {
      const size_t q = nb[j];
      const double xq[3] = {pts[q].position.x, pts[q].position.y, pts[q].position.z};
      for (int c = 0; c < 3; ++c) { dX[m][c] = (double)dustRest[q*3+c] - (double)dustRest[i*3+c]; dx[m][c] = xq[c] - xi[c]; }
      for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) { A[r][c] += dX[m][r] * dX[m][c]; B[r][c] += dx[m][r] * dX[m][c]; }
    }
    // A thin disc's neighbours lie nearly in a plane and say nothing across
    // it: lean the fit toward "unchanged" by a little, in every direction.
    const double reg = 0.05 * (A[0][0] + A[1][1] + A[2][2]) / 3.0;
    if (!(reg > 0.0)) continue;
    for (int c = 0; c < 3; ++c) { A[c][c] += reg; B[c][c] += reg; }
    double inv[3][3];
    const double det = A[0][0]*(A[1][1]*A[2][2] - A[1][2]*A[2][1]) - A[0][1]*(A[1][0]*A[2][2] - A[1][2]*A[2][0]) + A[0][2]*(A[1][0]*A[2][1] - A[1][1]*A[2][0]);
    if (!(std::fabs(det) > 0.0)) continue;
    inv[0][0] = (A[1][1]*A[2][2] - A[1][2]*A[2][1]) / det; inv[0][1] = (A[0][2]*A[2][1] - A[0][1]*A[2][2]) / det; inv[0][2] = (A[0][1]*A[1][2] - A[0][2]*A[1][1]) / det;
    inv[1][0] = (A[1][2]*A[2][0] - A[1][0]*A[2][2]) / det; inv[1][1] = (A[0][0]*A[2][2] - A[0][2]*A[2][0]) / det; inv[1][2] = (A[0][2]*A[1][0] - A[0][0]*A[1][2]) / det;
    inv[2][0] = (A[1][0]*A[2][1] - A[1][1]*A[2][0]) / det; inv[2][1] = (A[0][1]*A[2][0] - A[0][0]*A[2][1]) / det; inv[2][2] = (A[0][0]*A[1][1] - A[0][1]*A[1][0]) / det;
    double F[3][3];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) F[r][c] = B[r][0]*inv[0][c] + B[r][1]*inv[1][c] + B[r][2]*inv[2][c];
    double res = 0.0, tot = 0.0;
    for (int j = 0; j < m; ++j) for (int r = 0; r < 3; ++r) {
      const double e = dx[j][r] - (F[r][0]*dX[j][0] + F[r][1]*dX[j][1] + F[r][2]*dX[j][2]);
      res += e * e; tot += dx[j][r] * dx[j][r];
    }
    const double rho = tot > 0.0 ? std::clamp(res / tot, 0.0, 1.0) : 0.0;
    anchorRho[k][i] = (uint8_t)std::lround(rho * 63.0);
    // F F^T: what the neighbourhood looks like now. Its longest direction.
    double C[3][3];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) C[r][c] = F[r][0]*F[c][0] + F[r][1]*F[c][1] + F[r][2]*F[c][2];
    double v[3] = {C[0][0] + 0.61*C[0][1] + 0.37*C[0][2], C[1][0] + 0.61*C[1][1] + 0.37*C[1][2], C[2][0] + 0.61*C[2][1] + 0.37*C[2][2]};
    double lam = 0.0;
    for (int it = 0; it < 24; ++it) {
      const double l = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
      if (!(l > 0.0)) break;
      for (double& u : v) u /= l;
      const double w[3] = {C[0][0]*v[0] + C[0][1]*v[1] + C[0][2]*v[2], C[1][0]*v[0] + C[1][1]*v[1] + C[1][2]*v[2], C[2][0]*v[0] + C[2][1]*v[1] + C[2][2]*v[2]};
      lam = v[0]*w[0] + v[1]*w[1] + v[2]*w[2];
      v[0] = w[0]; v[1] = w[1]; v[2] = w[2];
    }
    const double vl = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    const double detF = F[0][0]*(F[1][1]*F[2][2] - F[1][2]*F[2][1]) - F[0][1]*(F[1][0]*F[2][2] - F[1][2]*F[2][0]) + F[0][2]*(F[1][0]*F[2][1] - F[1][1]*F[2][0]);
    if (!(vl > 0.0) || !(lam > 0.0) || !(std::fabs(detF) > 1e-9)) continue;
    // longer than the neighbourhood's own size now, so a cloud that only swelled measures none
    const double t = std::clamp((rho - 0.3) / 0.4, 0.0, 1.0);
    const double amount = std::clamp(std::sqrt(lam) / std::cbrt(std::fabs(detF)) - 1.0, 0.0, longMax) * (1.0 - t * t * (3.0 - 2.0 * t));
    // against the star's own place: out, round, up
    const double ap = ax[0]*xi[0] + ax[1]*xi[1] + ax[2]*xi[2];
    double rv[3] = {xi[0] - ax[0]*ap, xi[1] - ax[1]*ap, xi[2] - ax[2]*ap};
    const double rl = std::sqrt(rv[0]*rv[0] + rv[1]*rv[1] + rv[2]*rv[2]);
    if (!(rl > 0.0) || !(amount > 0.0)) continue;
    for (double& u : rv) u /= rl;
    const double tv[3] = {ax[1]*rv[2] - ax[2]*rv[1], ax[2]*rv[0] - ax[0]*rv[2], ax[0]*rv[1] - ax[1]*rv[0]};
    double o[3] = {(v[0]*rv[0] + v[1]*rv[1] + v[2]*rv[2]) / vl * amount, (v[0]*tv[0] + v[1]*tv[1] + v[2]*tv[2]) / vl * amount,
                   (v[0]*ax[0] + v[1]*ax[1] + v[2]*ax[2]) / vl * amount};
    // a direction has no sign; give it the other anchor's, or the blend of the two cancels
    if (other.size() == n * 4 && o[0]*other[i*4] + o[1]*other[i*4+1] + o[2]*other[i*4+2] < 0.0) for (double& u : o) u = -u;
    buf[i*4] = (float)o[0]; buf[i*4+1] = (float)o[1]; buf[i*4+2] = (float)o[2];
  }
}

bool CloudObject::particlesAtFrame(long frame, std::vector<CloudParticle>& out) const {
  const RenderedObject& ro = renderedObject;
  const size_t n = ro.cloudParticles.size();
  if (frame == (long)timeframe) { out = ro.cloudParticles; return true; }
  const ParticleSnapshot* snaps = nullptr;
  if (frame == 0 && initialSnaps.size() == n) snaps = initialSnaps.data();
  else if (frame > 0 && frameStore && (size_t)frame <= frameStore->totalFrames() &&
           frameStore->recordSize() == n * sizeof(ParticleSnapshot))
    snaps = static_cast<const ParticleSnapshot*>(frameStore->get((size_t)frame - 1));
  if (!snaps) return false;
  out.resize(n);
  for (size_t i = 0; i < n; ++i)
    out[i] = CloudParticle{snaps[i].position, snaps[i].velocity, vec3{0, 0, 0}, ro.cloudParticles[i].mass};
  return true;
}

void CloudObject::updateLiveDust() {
  static const bool on = []{ const char* e = std::getenv("DUST_LIVE"); return !e || std::atoi(e) != 0; }();
  RenderedObject& ro = renderedObject;
  const double yrs = playedYears();
  const long   f   = (long)timeframe;
  if (identitySeen != ro.identityGen) {            // frozen in the draw that followed the last look
    const bool first = identitySeen == ~0u;
    identitySeen  = ro.identityGen;
    identityYears = first ? yrs : dustPrevYears;
    identityFrame = first ? f : dustPrevFrame;
  }
  if (!ro.movedSinceFreeze) { identityYears = yrs; identityFrame = f; }
  dustPrevYears = yrs; dustPrevFrame = f;
  const size_t n = ro.cloudParticles.size();
  const bool live = on && !ro.isStarfield && ro.movedSinceFreeze && yrs != identityYears && playedStepYears > 0.0 &&
                    n > 0 && ro.frozenCrowd.size() == n;
  if (!live) {
    ro.dustLive = false;
    anchorFrame[0] = anchorFrame[1] = -1;
    crowdOwed[0] = crowdOwed[1] = -1;
    return;
  }
  static const float wide = []{ const char* e = std::getenv("DUST_WIDE"); return e ? (float)std::atof(e) : 1.8f; }();
  static const float lng  = []{ const char* e = std::getenv("DUST_LONG"); return e ? (float)std::atof(e) : 2.5f; }();
  ro.dustWide = wide;
  ro.dustLong = lng;
  const double a[3] = {ro.weaveAxis[0], ro.weaveAxis[1], ro.weaveAxis[2]};
  if (patternGen != ro.identityGen || dustRest.size() != n * 3) {
    PerfCpu perfScope("job: dust neighbours");
    double L = 0.0, I = 0.0, v2 = 0.0, m = 0.0;
    for (const CloudParticle& p : ro.cloudParticles) {
      const double r[3] = {p.position.x, p.position.y, p.position.z};
      const double v[3] = {p.velocity.x, p.velocity.y, p.velocity.z};
      const double ra   = r[0]*a[0] + r[1]*a[1] + r[2]*a[2];
      L  += (double)p.mass * ((r[1]*v[2] - r[2]*v[1]) * a[0] + (r[2]*v[0] - r[0]*v[2]) * a[1] + (r[0]*v[1] - r[1]*v[0]) * a[2]);
      I  += (double)p.mass * (r[0]*r[0] + r[1]*r[1] + r[2]*r[2] - ra*ra);
      v2 += (double)p.mass * (v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
      m  += (double)p.mass;
    }
    patternOmega = (I > 0.0) ? L / I : 0.0;      // only turns the grid the arm lanes are measured on
    patternSpeed = (m > 0.0) ? std::sqrt(v2 / m) : 0.0;
    patternGen   = ro.identityGen;
    // Where the stars stood at the freeze, and who stood around each: up to
    // kDustNbr of the stars within one patch, taken evenly from all of them.
    std::vector<CloudParticle> rest;
    if (!particlesAtFrame(identityFrame, rest)) rest = ro.cloudParticles;
    dustRest.resize(n * 3);
    for (size_t i = 0; i < n; ++i) { dustRest[i*3] = rest[i].position.x; dustRest[i*3+1] = rest[i].position.y; dustRest[i*3+2] = rest[i].position.z; }
    dustCount = (ro.softRef > 0 && (size_t)ro.softRef < n) ? (size_t)ro.softRef : n;
    dustNbr.assign(dustCount * kDustNbr, ~0u);
    const double R = 2.0 * (double)ro.hashScale;
    if (R > 0.0) {
      auto key = [&](long long x, long long y, long long z) {
        return (uint64_t)((x + (1 << 20)) & 0x1FFFFF) << 42 | (uint64_t)((y + (1 << 20)) & 0x1FFFFF) << 21 | (uint64_t)((z + (1 << 20)) & 0x1FFFFF);
      };
      std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
      cells.reserve(n);
      for (size_t i = 0; i < n; ++i)
        cells[key((long long)std::floor(dustRest[i*3] / R), (long long)std::floor(dustRest[i*3+1] / R), (long long)std::floor(dustRest[i*3+2] / R))].push_back((uint32_t)i);
      std::vector<uint32_t> cand;
      for (size_t i = 0; i < dustCount; ++i) {
        cand.clear();
        const long long cx = (long long)std::floor(dustRest[i*3] / R), cy = (long long)std::floor(dustRest[i*3+1] / R), cz = (long long)std::floor(dustRest[i*3+2] / R);
        for (long long z = cz - 1; z <= cz + 1; ++z) for (long long y = cy - 1; y <= cy + 1; ++y) for (long long x = cx - 1; x <= cx + 1; ++x) {
          auto it = cells.find(key(x, y, z));
          if (it == cells.end()) continue;
          for (uint32_t q : it->second) {
            if (q == i) continue;
            const double dx = (double)dustRest[q*3] - dustRest[i*3], dy = (double)dustRest[q*3+1] - dustRest[i*3+1], dz = (double)dustRest[q*3+2] - dustRest[i*3+2];
            if (dx*dx + dy*dy + dz*dz < R * R) cand.push_back(q);
          }
        }
        if (cand.size() < 4) continue;                       // too few to say anything: the plain label
        const size_t take = std::min(cand.size(), (size_t)kDustNbr);
        for (size_t j = 0; j < take; ++j) dustNbr[i * kDustNbr + j] = cand[j * cand.size() / take];
      }
    }
    anchorFrame[0] = anchorFrame[1] = -1;
    crowdOwed[0] = crowdOwed[1] = -1;
    crowdJob.reset();
  }
  // The stars of a frame, turned back by how far the cloud has turned as a
  // whole by then: the grid the arm lanes are measured on goes round with it.
  auto turnBack = [&](long frame, std::vector<CloudParticle>& pts) {
    const double ang = std::fmod(patternOmega * (playedBase + (double)frame * playedStepYears), 6.283185307179586);
    const double c = std::cos(ang), s = std::sin(ang);
    for (CloudParticle& q : pts) {
      const double p[3] = {q.position.x, q.position.y, q.position.z};
      const double ap   = a[0]*p[0] + a[1]*p[1] + a[2]*p[2];
      const double cr[3] = {a[1]*p[2] - a[2]*p[1], a[2]*p[0] - a[0]*p[2], a[0]*p[1] - a[1]*p[0]};
      q.position = vec3{(float)(p[0]*c - cr[0]*s + a[0]*ap*(1.0 - c)), (float)(p[1]*c - cr[1]*s + a[1]*ap*(1.0 - c)),
                        (float)(p[2]*c - cr[2]*s + a[2]*ap*(1.0 - c))};
    }
  };
  auto pack = [&](int k) {
    std::vector<float>& buf = ro.anchorBuf[k];
    for (size_t i = 0; i < n; ++i) buf[i*4 + 3] = anchorCrowd[k][i] + 512.0f * (float)anchorRho[k][i];
    ro.anchorSend[k] = true;
  };
  // How far apart the two measurements are, in recorded frames.
  static const double periodK = []{ const char* e = std::getenv("DUST_PERIOD"); return e ? std::atof(e) : 3.0; }();
  long N = 128;
  if (patternSpeed > 0.0)
    N = (long)std::clamp(periodK * (double)ro.hashScale / (patternSpeed * playedStepYears), 8.0, 1.0e6);
  N += N & 1;                                         // even, so the half period is a whole frame
  const long want[2] = { (f / N) * N, (f < N / 2) ? 0 : ((f - N / 2) / N) * N + N / 2 };
  ro.dustMix = (float)std::fabs(2.0 * (double)(f % N) / (double)N - 1.0);   // 1 just as the first anchor is retaken, 0 as the second is

  for (int k = 0; k < 2; ++k) {
    if (anchorFrame[k] == want[k]) continue;
    PerfCpu perfScope("job: dust anchor");
    std::vector<float>& buf = ro.anchorBuf[k];
    const bool had = buf.size() == n * 4 && anchorCrowd[k].size() == n;
    const bool atFreeze = want[k] == identityFrame;   // the frozen measure IS this frame's
    if (!had) { buf.assign(n * 4, 0.0f); anchorCrowd[k] = ro.frozenCrowd; ro.anchorStruct[k] = ro.frozenStructure; }
    if (atFreeze) { anchorCrowd[k] = ro.frozenCrowd; ro.anchorStruct[k] = ro.frozenStructure; }
    // else the crowding is the last one's until its own is measured; its share is zero now
    std::vector<CloudParticle> pts;
    if (!particlesAtFrame(want[k], pts)) pts = ro.cloudParticles;    // not in the recording any more: as they stand
    measureDustPull(pts, k);
    anchorFrame[k] = want[k];
    crowdOwed[k]   = atFreeze ? -1 : want[k];
    if (!atFreeze && !sGalaxyPrepAsync) {              // a capture or a recording: measured now
      turnBack(want[k], pts);
      RenderedObject::IdentityPrep id;
      RenderedObject::PrepareIdentity(pts, id, true);
      if (id.ident.size() == n * 4) {
        for (size_t i = 0; i < n; ++i) anchorCrowd[k][i] = id.ident[i*4 + 3];
        ro.anchorStruct[k] = id.structure;
      }
      crowdOwed[k] = -1;
    }
    pack(k);
  }
  if (crowdJob && crowdJob->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    const RenderedObject::IdentityPrep id = crowdJob->get();
    const int k = crowdJobAnchor;
    if (crowdGen == ro.identityGen && anchorFrame[k] == crowdJobFrame && id.ident.size() == n * 4 &&
        ro.anchorBuf[k].size() == n * 4 && anchorCrowd[k].size() == n && anchorRho[k].size() == n) {
      for (size_t i = 0; i < n; ++i) anchorCrowd[k][i] = id.ident[i*4 + 3];
      ro.anchorStruct[k] = id.structure;
      pack(k);
      if (crowdOwed[k] == crowdJobFrame) crowdOwed[k] = -1;
    }
    crowdJob.reset();
  }
  for (int k = 0; k < 2 && !crowdJob; ++k) {
    if (crowdOwed[k] < 0 || crowdOwed[k] != anchorFrame[k]) continue;
    std::vector<CloudParticle> pts;
    if (!particlesAtFrame(crowdOwed[k], pts)) pts = ro.cloudParticles;
    turnBack(crowdOwed[k], pts);
    crowdJobAnchor = k;
    crowdJobFrame  = crowdOwed[k];
    crowdGen       = ro.identityGen;
    crowdJob = std::make_shared<std::future<RenderedObject::IdentityPrep>>(std::async(std::launch::async,
      [](std::vector<CloudParticle> p) { RenderedObject::IdentityPrep id; RenderedObject::PrepareIdentity(p, id, true); return id; },
      std::move(pts)));
  }
  ro.dustLive = true;
}

// ── Update ──────────────────────────────────────────────────────────────────
void CloudObject::Update(Renderer& renderer, const std::vector<PhysicsObjectStructure>& physicsObjects){
  // Identity/render transitions. Enabling physics on a chunk-rendered galaxy
  // PROMOTES it to real particles; disabling physics on a promoted galaxy
  // DEMOTES the render back to cheap LOD chunks while the particles stay as
  // the object's identity (what you simulated is what you keep seeing).
  // Particles are wanted either because the cloud simulates, or because it is
  // close enough to be rendered by the ordinary pipeline.
  updateLiveDust();
  const bool wantParticles = simulatePhysics || nearPromoted;
  if (wantParticles && renderedObject.isStarfield) {
    if (renderedObject.isGalaxy || !renderedObject.cloudParticles.empty()) {
      // Ticking Simulate is a click and does not wait; coming near does, as a
      // stand-in, until its stars are ready.
      if (simulatePhysics || GalaxyPrepReady(*this)) materializeGalaxy();
    }
    else if (simulatePhysics)
      simulatePhysics = false;   // catalogue starfield: no recipe, no velocities
    else
      nearPromoted = false;      // nothing to build it from
  } else if (!wantParticles && demoteToChunks && !renderedObject.isStarfield) {
    stripDarkMatter();   // DM must never become chunk stars
    if (simDirty) {
      renderedObject.BuildStarfieldFromParticles();
    } else if (renderedObject.isGalaxy) {
      // Never actually simulated: the recipe is still the truth. Drop the
      // particles and hand the galaxy back to the LOD ladder.
      renderedObject.cloudParticles.clear();
      renderedObject.UVObjectMeshBuffer.clear();
      renderedObject.releaseCloudGlObjects();
      GalaxyDesc d = renderedObject.galaxyDesc;   // copy: Build overwrites it
      renderedObject.BuildGalaxyStarfield(d, std::min(renderedObject.galaxyFullStars, 128));
      demoteToChunks = false;
    } else {
      renderedObject.BuildStarfieldFromParticles();
    }
  }

  // Keyframe-driven clouds animate the whole-cloud transform from the timeline
  // instead of simulating particle gravity.
  if(!simulatePhysics)
  {
    if(!renderer.paused || renderer.playheadMoved) {
      dvec3 p(position.x, position.y, position.z);
      Renderer::InterpolateKeyframeTransform(keyframes, renderer.timelinePlayhead,
                                             p, rotationDeg);
      // Keep the double: routing this through vec3 re-quantised every
      // non-simulated cloud's position to the float grid (~1e8 AU at 1e15 AU)
      // every frame, whether or not it had any keyframes.
      position = p;
    }
    renderedObject.coordinates = position;
    renderedObject.rotationDeg = rotationDeg;
    // A far galaxy is skipped or batched before any of the uploads below.
    // A cluster far too small to see is not drawn at all: there can be a few
    // dozen, and each is three passes over a few thousand points.
    if (uniClusterKey >= 0) {
      const double rx = (renderedObject.coordinates.x - gCamAnchor[0]) + renderer.cameraTranslate[0];
      const double ry = (renderedObject.coordinates.y - gCamAnchor[1]) + renderer.cameraTranslate[1];
      const double rz = (renderedObject.coordinates.z - gCamAnchor[2]) + renderer.cameraTranslate[2];
      const double d  = std::sqrt(rx * rx + ry * ry + rz * rz);
      const double tanV = std::tan((double)renderer.zoom * 3.14159265358979 / 360.0);
      const double px = (d > 0.0 && tanV > 1e-9)
                          ? 3.0 * (double)renderedObject.cloudRmsRadius / (tanV * d) * 0.5 * (double)renderer.GetFbHeight()
                          : 1e9;
      if (renderedObject.cloudRmsRadius > 0.0f && px < 1.0) return;
    }
    renderedObject.cacheAppearance(drawTemperature(), renderMode);
    renderedObject.uploadNebulaScatterScale(nebulaScatterScale);
    renderedObject.uploadParticleSizeSpread(particleSizeSpread);
    renderedObject.farFreezable = keyframes.empty() && uniClusterKey < 0;
    renderedObject.cardOk = renderedObject.farFreezable && uniIndex >= 0 && renderMode == 0;
    // A cluster inside a galaxy is a small cloud of thousands of wide glow
    // lobes: a few in view cost more than the galaxy they are in. One that
    // stands still is drawn once and shown as a card (CLUSTER_CARDS=0 = off).
    if (uniClusterKey >= 0) {
      static const bool clusterCards = []{ const char* e = std::getenv("CLUSTER_CARDS"); return !e || std::atoi(e) != 0; }();
      renderedObject.cardSplit = true;
      renderedObject.cardOk = clusterCards && renderMode == 0 && keyframes.empty() && !simulatePhysics &&
                              position.x == cardPosLast.x && position.y == cardPosLast.y && position.z == cardPosLast.z;
      cardPosLast = position;
    }
    if (renderer.TryFarGalaxy(renderedObject)) return;
    // under a full daylight sky: no picture of it laid or made, nothing drawn
    if (renderedObject.drawnOnce() && renderer.SpaceHiddenNow()) { renderedObject.cloudFarHandled = true; return; }
    const int card = renderer.GalaxyCardState(renderedObject);
    if (card == 1) return;
    renderedObject.uploadTemperature(drawTemperature());
    renderedObject.uploadRenderMode(renderMode);
    renderedObject.uploadNebulaScatterScale(nebulaScatterScale);
    renderedObject.uploadParticleSizeSpread(particleSizeSpread);
    renderer.UploadCloudLook(renderedObject);
    if (card == 2) renderer.GalaxyCardBake(renderedObject);
    else { gCloudPointsOnly = card == 3; renderer.Draw(renderedObject); gCloudPointsOnly = false; }
    return;
  }

  renderedObject.coordinates = position;
  renderedObject.rotationDeg = rotationDeg;
  ensureFrameStore();

  if(!renderer.paused && !renderer.CloudHeld(this))
  {
    // GPU Barnes-Hut clouds are advanced once per frame, in lockstep across all
    // formations, by CloudObject::SimulateSharedForward (shared octree). Skip
    // their per-cloud forward stepping here so they aren't stepped twice.
    bool sharedHandled = (computeMethod == CloudComputeMethod::BarnesHutGPU
                          && gpuInitialized && renderer.playingForward);
    if(sharedHandled || dynRigid || dynStill)
    {
      // physics already advanced by the shared coordinator this frame — or the
      // cloud is RIGID at this step (dyn::TransportRigidClouds moves it as one
      // body; its particles stay put)
    }
    else if(renderer.playingForward)
    {
      int steps = renderer.framesThisTick;

      // Replay recorded frames: jump ahead, restore only the last one
      unsigned int total = frameStore ? (unsigned int)frameStore->totalFrames() : 0u;
      if (steps > 0 && timeframe < total)
      {
        unsigned int jump = std::min((unsigned int)steps, total - timeframe);
        const void* record = frameStore->get(timeframe + jump - 1);
        if (record) {
          restoreFromRecord(record, (int)renderedObject.cloudParticles.size(), renderedObject);
        }
        // If GPU mode, re-upload to GPU so octree builds from correct state
        if (computeMethod == CloudComputeMethod::BarnesHutGPU && gpuInitialized) {
          uploadParticlesToGPU();
        }
        timeframe += jump;
        steps -= (int)jump;
      }

      // Simulate remaining steps at the head. A cloud whose own step is too
      // coarse (a collapse shortening its dynamical time) integrates its
      // internal orbits at dt/M to stay resolved instead of freezing; M is 1
      // for a resolved cloud, so that case is unchanged (see dynamics.h).
      const int   M        = std::max(1, dynSubsteps);
      const float subSpeed = renderer.simSpeed / (float)M;
      for (int s = 0; s < steps; ++s)
      {
        if (frameStore && frameStore->totalFrames() == 0)
          initialSnaps = renderedObject.getParticleSnapshots();

        for (int sub = 0; sub < M; ++sub) {
          if (computeMethod == CloudComputeMethod::BarnesHutGPU) {
            if (!gpuInitialized) initGPU();
            if (gpuInitialized) {
              dispatchBarnesHut(physicsObjects, subSpeed);
            } else {
              // Fallback to CPU if init failed
              renderedObject.UpdateCloudPhysics(physicsObjects, subSpeed);
            }
          } else {
            renderedObject.UpdateCloudPhysics(physicsObjects, subSpeed);
          }
        }
        // Record the frame
        if (frameStore) {
          auto snaps = renderedObject.getParticleSnapshots();
          if (!snaps.empty()) frameStore->push(snaps.data());
        }
        simDirty = true;
        timeframe++;
      }
    }
    else
    {
      // Playing backward — step framesThisTick frames back
      if(frameStore && frameStore->totalFrames() > 0 && renderer.framesThisTick > 0)
      {
        unsigned int maxFrame = static_cast<unsigned int>(frameStore->totalFrames()) - 1;
        if (timeframe > maxFrame) timeframe = maxFrame;

        const void* record = frameStore->get(timeframe);
        if (record) {
          restoreFromRecord(record, (int)renderedObject.cloudParticles.size(), renderedObject);
        }
        if (computeMethod == CloudComputeMethod::BarnesHutGPU && gpuInitialized) {
          uploadParticlesToGPU();
        }
        unsigned int back = (unsigned int)renderer.framesThisTick;
        timeframe = (timeframe > back) ? timeframe - back : 0;
      }
    }
  }

  // Upload cloud appearance settings before rendering
  renderedObject.uploadTemperature(temperature);
  renderedObject.uploadRenderMode(renderMode);
  renderedObject.uploadNebulaScatterScale(nebulaScatterScale);
  renderedObject.uploadParticleSizeSpread(particleSizeSpread);

  renderer.Draw(renderedObject);
}

void CloudObject::setTimeframeAndRestore(unsigned int frame)
{
  ensureFrameStore();
  // A rigid or still cloud counted frames without recording any: scrubbing
  // moves that count (and a rigid one's place on its orbit, taken up again at
  // the next step), or playback would resume from where it had got to.
  if (simulatePhysics && (dynRigid || dynStill) && coastHead > 0) {
    const unsigned int to = std::min(frame, coastHead);
    dynElapsed += ((double)to - (double)timeframe) * dynStepYears;
    timeframe = to;
  }
  if(!frameStore || frameStore->totalFrames() == 0) return;
  unsigned int maxFrame = static_cast<unsigned int>(frameStore->totalFrames()) - 1;
  if (frame > maxFrame && timeframe > maxFrame) return;   // past the recorded part: nothing to restore
  timeframe = (frame <= maxFrame) ? frame : maxFrame;
  const void* record = frameStore->get(timeframe);
  if (record) {
    restoreFromRecord(record, (int)renderedObject.cloudParticles.size(), renderedObject);
  }
  // Sync GPU if in Barnes-Hut mode
  if (computeMethod == CloudComputeMethod::BarnesHutGPU && gpuInitialized) {
    uploadParticlesToGPU();
  }
}

void CloudObject::clearRecording()
{
  if (frameStore) frameStore->clear();
  playedBase += (double)timeframe * playedStepYears;
  playedStepYears = 0.0;
  timeframe = 0;
  coastHead = 0;
  dynRigid   = false;   // same as PhysicsObject::clearRecording: re-enter from the current state
  dynStill   = false;
  dynSubsteps = 1;
  dynElapsed = 0.0;
  dynMass    = 0.0;     // and re-measure
}

void CloudObject::startFromHere()
{
  clearRecording();
  initialSnaps.clear();
  playedStart = playedBase;
}

void CloudObject::resetToInitial()
{
  if (!initialSnaps.empty()) {
    renderedObject.setParticleSnapshots(initialSnaps);
    if (computeMethod == CloudComputeMethod::BarnesHutGPU && gpuInitialized)
      uploadParticlesToGPU();
    simDirty = false;   // back at the pre-simulation state: recipe is truth again
  }
  clearRecording();
  playedBase = playedStart;
}

CloudObject::CloudObject(const vec3& position, int objectCount, float (*distributionFunction)(float x, float y, float z), const vec3& size){
  renderedObject.GenerateMeshCloud(objectCount, distributionFunction, size);
  this->position = position;
  renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
  // frameStore is lazy-init'd in ensureFrameStore() once particle count is known
}

CloudObject::CloudObject(const vec3& position, const std::string& formationPath){
  this->position = dvec3(position);
  this->formationFile = formationPath;

  // A .starfield is a chunked binary catalogue (millions of stars) rather than
  // a JSON formation: it loads straight into one static VBO and is drawn as
  // culled, budgeted chunks. No physics — these are fixed stars.
  if (formationPath.size() > 10 &&
      formationPath.compare(formationPath.size() - 10, 10, ".starfield") == 0) {
    renderedObject.LoadStarfield(formationPath);
    renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
    simulatePhysics = false;
    return;
  }

  // Load formation JSON
  PerfCpu perfScope("job: formation file load");
  std::ifstream file(formationPath);
  if (!file.is_open()) {
    std::cerr << "[CloudObject] Failed to open formation file: " << formationPath << "\n";
    // Fallback: create a tiny procedural cloud
    renderedObject.GenerateMeshCloud(100, [](float,float,float){ return 1.0f; }, vec3{1,1,1});
    renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
    return;
  }

  nlohmann::json root = nlohmann::json::parse(file);
  float defaultMass = root.value("particleMass", 0.02f);

  const auto& jsonParticles = root["particles"];
  std::vector<CloudParticle> cloudData;
  cloudData.reserve(jsonParticles.size());

  for (const auto& p : jsonParticles) {
    CloudParticle cp;
    const auto& pos = p["position"];
    cp.position = vec3{pos[0].get<float>(), pos[1].get<float>(), pos[2].get<float>()};

    const auto& vel = p["velocity"];
    cp.velocity = vec3{vel[0].get<float>(), vel[1].get<float>(), vel[2].get<float>()};

    if (p.contains("acceleration")) {
      const auto& acc = p["acceleration"];
      cp.acceleration = vec3{acc[0].get<float>(), acc[1].get<float>(), acc[2].get<float>()};
    } else {
      cp.acceleration = vec3{0,0,0};
    }

    cp.mass = p.value("mass", defaultMass);
    cloudData.push_back(cp);
  }

  renderedObject.LoadCloudFromFormation(cloudData);
  renderedObject.softRef    = root.value("softRef", 0);
  renderedObject.lightCount = root.value("lightCount", 0);
  renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
  // frameStore is lazy-init'd in ensureFrameStore() once particle count is known
}

CloudObject::CloudObject(const vec3& pos, std::vector<CloudParticle> pts) {
  this->position = dvec3(pos);
  renderedObject.LoadCloudFromFormation(pts);
  renderedObject.setupShaders("src/shaders/cloudVert.glsl", "src/shaders/cloudFrag.glsl");
}

CloudObject::~CloudObject() {
  destroyGPU();
}

void CloudObject::SetShaders(const std::string& vertShaderPath, const std::string& fragShaderPath){
  renderedObject.setupShaders(vertShaderPath, fragShaderPath);
}

void CloudObject::boundsEstimate(dvec3& center, double& radius) const {
  if (renderedObject.isStarfield && !renderedObject.starChunks.empty()) {
    // Chunk centres rotate with the cloud (matching drawStarfieldChunks); a
    // rotated chunk's axis-aligned bounds can grow to the cube half-diagonal.
    double rotD[9];
    const vec3& rd = renderedObject.rotationDeg;
    const bool hasRot = (rd.x != 0.0f || rd.y != 0.0f || rd.z != 0.0f);
    if (hasRot) EulerDegToMat3d(rd, rotD);
    vec3 lo{1e30f,1e30f,1e30f}, hi{-1e30f,-1e30f,-1e30f};
    for (const auto& sc : renderedObject.starChunks) {
      double cx = sc.center.x, cy = sc.center.y, cz = sc.center.z;
      double ext = sc.extent;
      if (hasRot) {
        double rx = rotD[0]*cx + rotD[1]*cy + rotD[2]*cz;
        double ry = rotD[3]*cx + rotD[4]*cy + rotD[5]*cz;
        double rz = rotD[6]*cx + rotD[7]*cy + rotD[8]*cz;
        cx = rx; cy = ry; cz = rz;
        ext *= 1.7320508;
      }
      lo.x = std::min(lo.x, (float)(cx - ext)); hi.x = std::max(hi.x, (float)(cx + ext));
      lo.y = std::min(lo.y, (float)(cy - ext)); hi.y = std::max(hi.y, (float)(cy + ext));
      lo.z = std::min(lo.z, (float)(cz - ext)); hi.z = std::max(hi.z, (float)(cz + ext));
    }
    center = dvec3{ position.x + (lo.x+hi.x)*0.5,
                    position.y + (lo.y+hi.y)*0.5,
                    position.z + (lo.z+hi.z)*0.5 };
    radius = std::max(std::max(hi.x-lo.x, hi.y-lo.y), hi.z-lo.z) * 0.5;
    if (radius <= 0.0) radius = 1.0;
    return;
  }

  const auto& buf = renderedObject.UVObjectMeshBuffer;
  size_t n = buf.size() / 3;
  if (n == 0) { center = renderedObject.coordinates; radius = 1.0; return; }

  // Two passes over every point, and asked for several times a frame (scene
  // scale, overlays, the scene list): the answer is kept until the points
  // change.
  const bool keep = !renderedObject.cloudGpuDirty;
  if (keep && boundsKeptVersion == renderedObject.positionsVersion && boundsKeptN == n) {
    center = dvec3{ boundsKept[0] + renderedObject.coordinates.x,
                    boundsKept[1] + renderedObject.coordinates.y,
                    boundsKept[2] + renderedObject.coordinates.z };
    radius = boundsKept[3];
    return;
  }

  double cx = 0, cy = 0, cz = 0;
  for (size_t i = 0; i < n; ++i) {
    cx += buf[i*3]; cy += buf[i*3+1]; cz += buf[i*3+2];
  }
  cx /= (double)n; cy /= (double)n; cz /= (double)n;

  double r2sum = 0;
  for (size_t i = 0; i < n; ++i) {
    double dx = buf[i*3] - cx, dy = buf[i*3+1] - cy, dz = buf[i*3+2] - cz;
    r2sum += dx*dx + dy*dy + dz*dz;
  }
  // 2× RMS radius covers the bulk of the cloud without outlier blowup
  double rms = std::sqrt(r2sum / (double)n);

  center = dvec3{ cx + renderedObject.coordinates.x,
                  cy + renderedObject.coordinates.y,
                  cz + renderedObject.coordinates.z };
  radius = std::max(2.0 * rms, 0.1);
  if (keep) {
    boundsKept[0] = cx; boundsKept[1] = cy; boundsKept[2] = cz; boundsKept[3] = radius;
    boundsKeptVersion = renderedObject.positionsVersion; boundsKeptN = n;
  }
}

bool CloudObject::gravitySource(vec3& comWorld, float& totalMass) const {
  const auto& ps = renderedObject.cloudParticles;
  double mx = 0, my = 0, mz = 0, mtot = 0;
  for (const auto& p : ps) {
    double m = (double)p.mass;
    mx += (double)(p.position.x + position.x) * m;
    my += (double)(p.position.y + position.y) * m;
    mz += (double)(p.position.z + position.z) * m;
    mtot += m;
  }
  if (mtot <= 0.0) return false;
  comWorld  = vec3{(float)(mx / mtot), (float)(my / mtot), (float)(mz / mtot)};
  totalMass = (float)mtot;
  return true;
}


// ── Virial balance ───────────────────────────────────────────────────────────
double CloudObject::virialRatio() const {
  const auto& ps = renderedObject.particles();
  const size_t n = ps.size();
  if (n < 16) return 0.0;
  const size_t stride = std::max<size_t>(1, n / 4096);
  std::vector<double> rs, vs; double mtot = 0.0; size_t cnt = 0;
  for (size_t i = 0; i < n; i += stride) {
    const auto& p = ps[i];
    rs.push_back(std::sqrt((double)p.position.x*p.position.x + (double)p.position.y*p.position.y + (double)p.position.z*p.position.z));
    vs.push_back(std::sqrt((double)p.velocity.x*p.velocity.x + (double)p.velocity.y*p.velocity.y + (double)p.velocity.z*p.velocity.z));
    mtot += (double)p.mass; cnt++;
  }
  mtot *= (double)n / (double)cnt;
  std::nth_element(rs.begin(), rs.begin() + rs.size()/2, rs.end());
  std::nth_element(vs.begin(), vs.begin() + vs.size()/2, vs.end());
  const double rMed = rs[rs.size()/2], vMed = vs[vs.size()/2];
  if (rMed <= 0.0 || mtot <= 0.0) return 0.0;
  const double vh = (double)RenderedObject::HaloVCirc(renderedObject.haloVFlat, renderedObject.haloRCore, (float)rMed);
  const double vCirc = std::sqrt(units::kG * mtot / rMed + vh * vh);
  return (vCirc > 0.0) ? vMed / vCirc : 0.0;
}

void CloudObject::virializeMasses() {
  const double q = virialRatio();
  if (q <= 0.0) return;
  // v_circ scales as sqrt(M): to make v_circ == v_median, scale M by q^2.
  scaleMasses((float)(q * q));
}

void CloudObject::Resize(float k) {
  if (!(k > 0.0f) || k == 1.0f) return;
  RenderedObject& ro = renderedObject;
  const float vk = ro.isGalaxy ? 1.0f : 1.0f / std::sqrt(k);
  ro.Rescale(k, vk);
  scale *= k;
  for (ParticleSnapshot& s : initialSnaps) {
    s.position.x *= k;  s.position.y *= k;  s.position.z *= k;
    s.velocity.x *= vk; s.velocity.y *= vk; s.velocity.z *= vk;
  }
  for (float& v : dustRest) v *= k;
  gPace.simSpeed = -1.0f;                // a step part way through no longer matches and is given up (PaceSim)
  if (gpuInitialized) uploadParticlesToGPU();
  clearRecording();
}

void CloudObject::scaleMasses(float f) {
  massScale *= f;
  for (auto& p : renderedObject.cloudParticles) p.mass *= f;
  if (computeMethod == CloudComputeMethod::BarnesHutGPU && gpuInitialized) uploadParticlesToGPU();
  dynMass = 0.0;   // force the dynamics cache to refresh next frame
}


// ── Halo fit ─────────────────────────────────────────────────────────────────
bool CloudObject::fitHaloFromVelocities() {
  RenderedObject& ro = renderedObject;
  const auto& ps = ro.particles();
  const size_t n = ps.size();
  ro.haloVFlat = 0.0f; ro.haloRCore = 0.0f;
  haloResolved = true;
  if (n < 64) return false;
  const size_t stride = std::max<size_t>(1, n / 8192);
  // Rotation axis from total angular momentum.
  double Lx = 0, Ly = 0, Lz = 0;
  for (size_t i = 0; i < n; i += stride) {
    const auto& p = ps[i];
    Lx += (double)p.position.y * p.velocity.z - (double)p.position.z * p.velocity.y;
    Ly += (double)p.position.z * p.velocity.x - (double)p.position.x * p.velocity.z;
    Lz += (double)p.position.x * p.velocity.y - (double)p.position.y * p.velocity.x;
  }
  const double L = std::sqrt(Lx*Lx + Ly*Ly + Lz*Lz);
  if (L <= 0.0) return false;
  const double nx = Lx / L, ny = Ly / L, nz = Lz / L;
  // (r_perp, v_t) samples, then radial bins of median tangential speed.
  std::vector<std::pair<double,double>> pts; pts.reserve(n / stride + 1);
  double rMax = 0.0;
  for (size_t i = 0; i < n; i += stride) {
    const auto& p = ps[i];
    const double px = p.position.x, py = p.position.y, pz = p.position.z;
    const double along = px*nx + py*ny + pz*nz;
    const double qx = px - along*nx, qy = py - along*ny, qz = pz - along*nz;
    const double rp = std::sqrt(qx*qx + qy*qy + qz*qz);
    if (rp <= 0.0) continue;
    // specific angular momentum about the axis / r_perp = tangential speed
    const double hx = (double)py * p.velocity.z - (double)pz * p.velocity.y;
    const double hy = (double)pz * p.velocity.x - (double)px * p.velocity.z;
    const double hz = (double)px * p.velocity.y - (double)py * p.velocity.x;
    const double vt = (hx*nx + hy*ny + hz*nz) / rp;
    pts.push_back({rp, vt});
    rMax = std::max(rMax, rp);
  }
  if (pts.size() < 32 || rMax <= 0.0) return false;
  const int B = 14;
  std::vector<std::vector<double>> bins(B);
  for (auto& q : pts) {
    int b = std::min(B - 1, (int)(q.first / rMax * B));
    bins[b].push_back(q.second);
  }
  std::vector<double> br, bv;
  for (int b = 0; b < B; b++) {
    if (bins[b].size() < 8) continue;
    auto& v = bins[b];
    std::nth_element(v.begin(), v.begin() + v.size()/2, v.end());
    br.push_back((b + 0.5) * rMax / B);
    bv.push_back(v[v.size()/2]);
  }
  if (br.size() < 3) return false;
  // Sense of rotation is a sign; the halo is spherical, so fit |v|.
  double sgn = 0.0; for (double v : bv) sgn += v;
  if (sgn < 0.0) for (double& v : bv) v = -v;
  // Least squares over rc (log grid); vFlat has a closed form for each rc.
  double bestErr = 1e300, bestV = 0.0, bestRc = 0.0;
  for (int k = 0; k <= 60; k++) {
    const double rc = rMax * std::pow(10.0, -3.0 + 3.0 * k / 60.0);   // 0.001 R .. R
    double sfv = 0, sff = 0;
    for (size_t i = 0; i < br.size(); i++) { const double f = br[i] / (br[i] + rc); sfv += f * bv[i]; sff += f * f; }
    if (sff <= 0.0) continue;
    const double vf = sfv / sff;
    double err = 0; for (size_t i = 0; i < br.size(); i++) { const double e = vf * br[i] / (br[i] + rc) - bv[i]; err += e * e; }
    if (err < bestErr) { bestErr = err; bestV = vf; bestRc = rc; }
  }
  if (!(bestV > 0.0)) return false;
  ro.haloVFlat = (float)bestV;
  ro.haloRCore = (float)bestRc;
  return true;
}
