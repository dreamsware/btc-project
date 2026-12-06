#ifndef GPU_KANGAROO_SOLVER_H
#define GPU_KANGAROO_SOLVER_H

#include <memory> // Required for std::unique_ptr
#include "config.h"

// Forward-declare the coordinator class to avoid including its full header here.
// This is a C++ best practice that can improve compile times.
class MultiGPUCoordinator;

class GPUKangarooSolver {
public:
    // Constructor
    GPUKangarooSolver(const Config& config);
    
    // Destructor must be declared in the header...
    ~GPUKangarooSolver(); 

    // Public methods for controlling the solver
    bool initialize();
    void run(uint64_t max_iterations);

private:
    // Use a smart pointer to automatically manage the coordinator's memory.
    // This is safer and more modern than using raw `new` and `delete`.
    std::unique_ptr<MultiGPUCoordinator> coordinator_;
};

#endif // GPU_KANGAROO_SOLVER_H


