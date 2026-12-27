/* Jolt Physics unity build - compiled once with warning suppression. Excludes:
 * Compute/VK (GPU compute backend), Shaders (Jolt render wrappers). All other
 * Jolt subsystems included for full simulation capability. */

/* Jolt requires RTTI disabled or its own RTTI - JPH_NO_DEBUG is configured by
 * CMake in non-debug builds. Use Jolt's allocator shim. */
/* clang-format off */
#include "Jolt/Jolt.h"
/* clang-format on */

/* Core */
#include "Jolt/Core/Color.cpp"
#include "Jolt/Core/Factory.cpp"
#include "Jolt/Core/IssueReporting.cpp"
#include "Jolt/Core/JobSystemSingleThreaded.cpp"
#include "Jolt/Core/JobSystemThreadPool.cpp"
#include "Jolt/Core/JobSystemWithBarrier.cpp"
#include "Jolt/Core/LinearCurve.cpp"
#include "Jolt/Core/Memory.cpp"
#include "Jolt/Core/Profiler.cpp"
#include "Jolt/Core/RTTI.cpp"
#include "Jolt/Core/Semaphore.cpp"
#include "Jolt/Core/StringTools.cpp"
#include "Jolt/Core/TickCounter.cpp"

/* Math */
#include "Jolt/Math/Vec3.cpp"

/* Geometry */
#include "Jolt/Geometry/ConvexHullBuilder.cpp"
#include "Jolt/Geometry/ConvexHullBuilder2D.cpp"
#include "Jolt/Geometry/Indexify.cpp"
#include "Jolt/Geometry/OrientedBox.cpp"

/* AABBTree */
#include "Jolt/AABBTree/AABBTreeBuilder.cpp"

/* TriangleSplitter */
#include "Jolt/TriangleSplitter/TriangleSplitter.cpp"
#include "Jolt/TriangleSplitter/TriangleSplitterBinning.cpp"
#include "Jolt/TriangleSplitter/TriangleSplitterMean.cpp"

/* ObjectStream */
#include "Jolt/ObjectStream/ObjectStream.cpp"
#include "Jolt/ObjectStream/ObjectStreamBinaryIn.cpp"
#include "Jolt/ObjectStream/ObjectStreamBinaryOut.cpp"
#include "Jolt/ObjectStream/ObjectStreamIn.cpp"
#include "Jolt/ObjectStream/ObjectStreamOut.cpp"
#include "Jolt/ObjectStream/ObjectStreamTextIn.cpp"
#include "Jolt/ObjectStream/ObjectStreamTextOut.cpp"
#include "Jolt/ObjectStream/SerializableObject.cpp"
#include "Jolt/ObjectStream/TypeDeclarations.cpp"

/* Compute (CPU backend only - skip VK) */
#include "Jolt/Compute/CPU/ComputeBufferCPU.cpp"
#include "Jolt/Compute/CPU/ComputeQueueCPU.cpp"
#include "Jolt/Compute/CPU/ComputeSystemCPU.cpp"
#include "Jolt/Compute/ComputeSystem.cpp"

/* Physics - Body */
#include "Jolt/Physics/Body/Body.cpp"
#include "Jolt/Physics/Body/BodyCreationSettings.cpp"
#include "Jolt/Physics/Body/BodyInterface.cpp"
#include "Jolt/Physics/Body/BodyManager.cpp"
#include "Jolt/Physics/Body/MassProperties.cpp"
#include "Jolt/Physics/Body/MotionProperties.cpp"

/* Physics - Collision / Broad Phase */
#include "Jolt/Physics/Collision/BroadPhase/BroadPhase.cpp"
#include "Jolt/Physics/Collision/BroadPhase/BroadPhaseBruteForce.cpp"
#include "Jolt/Physics/Collision/BroadPhase/BroadPhaseQuadTree.cpp"
#include "Jolt/Physics/Collision/BroadPhase/QuadTree.cpp"

/* Physics - Collision / Narrow Phase */
#include "Jolt/Physics/Collision/CastConvexVsTriangles.cpp"
#include "Jolt/Physics/Collision/CastSphereVsTriangles.cpp"
#include "Jolt/Physics/Collision/CollideConvexVsTriangles.cpp"
#include "Jolt/Physics/Collision/CollideSphereVsTriangles.cpp"
#include "Jolt/Physics/Collision/CollisionDispatch.cpp"
#include "Jolt/Physics/Collision/CollisionGroup.cpp"
#include "Jolt/Physics/Collision/EstimateCollisionResponse.cpp"
#include "Jolt/Physics/Collision/GroupFilter.cpp"
#include "Jolt/Physics/Collision/GroupFilterTable.cpp"
#include "Jolt/Physics/Collision/ManifoldBetweenTwoFaces.cpp"
#include "Jolt/Physics/Collision/NarrowPhaseQuery.cpp"
#include "Jolt/Physics/Collision/NarrowPhaseStats.cpp"
#include "Jolt/Physics/Collision/PhysicsMaterial.cpp"
#include "Jolt/Physics/Collision/PhysicsMaterialSimple.cpp"
#include "Jolt/Physics/Collision/TransformedShape.cpp"

/* Physics - Shapes */
#include "Jolt/Physics/Collision/Shape/BoxShape.cpp"
#include "Jolt/Physics/Collision/Shape/CapsuleShape.cpp"
#include "Jolt/Physics/Collision/Shape/CompoundShape.cpp"
#include "Jolt/Physics/Collision/Shape/ConvexHullShape.cpp"
#include "Jolt/Physics/Collision/Shape/ConvexShape.cpp"
#include "Jolt/Physics/Collision/Shape/CylinderShape.cpp"
#include "Jolt/Physics/Collision/Shape/DecoratedShape.cpp"
#include "Jolt/Physics/Collision/Shape/EmptyShape.cpp"
#include "Jolt/Physics/Collision/Shape/HeightFieldShape.cpp"
#include "Jolt/Physics/Collision/Shape/MeshShape.cpp"
#include "Jolt/Physics/Collision/Shape/MutableCompoundShape.cpp"
#include "Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.cpp"
#include "Jolt/Physics/Collision/Shape/PlaneShape.cpp"
#include "Jolt/Physics/Collision/Shape/RotatedTranslatedShape.cpp"
#include "Jolt/Physics/Collision/Shape/ScaledShape.cpp"
#include "Jolt/Physics/Collision/Shape/Shape.cpp"
#include "Jolt/Physics/Collision/Shape/SphereShape.cpp"
#include "Jolt/Physics/Collision/Shape/StaticCompoundShape.cpp"
#include "Jolt/Physics/Collision/Shape/TaperedCapsuleShape.cpp"
#include "Jolt/Physics/Collision/Shape/TaperedCylinderShape.cpp"
#include "Jolt/Physics/Collision/Shape/TriangleShape.cpp"

/* Physics - Constraints */
#include "Jolt/Physics/Constraints/ConeConstraint.cpp"
#include "Jolt/Physics/Constraints/Constraint.cpp"
#include "Jolt/Physics/Constraints/ConstraintManager.cpp"
#include "Jolt/Physics/Constraints/ContactConstraintManager.cpp"
#include "Jolt/Physics/Constraints/DistanceConstraint.cpp"
#include "Jolt/Physics/Constraints/FixedConstraint.cpp"
#include "Jolt/Physics/Constraints/GearConstraint.cpp"
#include "Jolt/Physics/Constraints/HingeConstraint.cpp"
#include "Jolt/Physics/Constraints/MotorSettings.cpp"
#include "Jolt/Physics/Constraints/PathConstraint.cpp"
#include "Jolt/Physics/Constraints/PathConstraintPath.cpp"
#include "Jolt/Physics/Constraints/PathConstraintPathHermite.cpp"
#include "Jolt/Physics/Constraints/PointConstraint.cpp"
#include "Jolt/Physics/Constraints/PulleyConstraint.cpp"
#include "Jolt/Physics/Constraints/RackAndPinionConstraint.cpp"
#include "Jolt/Physics/Constraints/SixDOFConstraint.cpp"
#include "Jolt/Physics/Constraints/SliderConstraint.cpp"
#include "Jolt/Physics/Constraints/SpringSettings.cpp"
#include "Jolt/Physics/Constraints/SwingTwistConstraint.cpp"
#include "Jolt/Physics/Constraints/TwoBodyConstraint.cpp"

/* Physics - Character */
#include "Jolt/Physics/Character/Character.cpp"
#include "Jolt/Physics/Character/CharacterBase.cpp"
#include "Jolt/Physics/Character/CharacterVirtual.cpp"

/* Physics - Hair */
#include "Jolt/Physics/Hair/Hair.cpp"
#include "Jolt/Physics/Hair/HairSettings.cpp"
#include "Jolt/Physics/Hair/HairShaders.cpp"

/* Physics - Vehicle */
#include "Jolt/Physics/Vehicle/MotorcycleController.cpp"
#include "Jolt/Physics/Vehicle/TrackedVehicleController.cpp"
#include "Jolt/Physics/Vehicle/VehicleAntiRollBar.cpp"
#include "Jolt/Physics/Vehicle/VehicleCollisionTester.cpp"
#include "Jolt/Physics/Vehicle/VehicleConstraint.cpp"
#include "Jolt/Physics/Vehicle/VehicleController.cpp"
#include "Jolt/Physics/Vehicle/VehicleDifferential.cpp"
#include "Jolt/Physics/Vehicle/VehicleEngine.cpp"
#include "Jolt/Physics/Vehicle/VehicleTrack.cpp"
#include "Jolt/Physics/Vehicle/VehicleTransmission.cpp"
#include "Jolt/Physics/Vehicle/Wheel.cpp"
#include "Jolt/Physics/Vehicle/WheeledVehicleController.cpp"

/* Physics - Core */
#include "Jolt/Physics/DeterminismLog.cpp"
#include "Jolt/Physics/IslandBuilder.cpp"
#include "Jolt/Physics/LargeIslandSplitter.cpp"
#include "Jolt/Physics/PhysicsScene.cpp"
#include "Jolt/Physics/PhysicsSystem.cpp"
#include "Jolt/Physics/PhysicsUpdateContext.cpp"
#include "Jolt/Physics/StateRecorderImpl.cpp"

/* Skeleton (required by RegisterTypes) */
#include "Jolt/Skeleton/SkeletalAnimation.cpp"
#include "Jolt/Skeleton/Skeleton.cpp"
#include "Jolt/Skeleton/SkeletonMapper.cpp"
#include "Jolt/Skeleton/SkeletonPose.cpp"

/* Ragdoll (required by RegisterTypes) */
#include "Jolt/Physics/Ragdoll/Ragdoll.cpp"

/* SoftBody (required by RegisterTypes) */
#include "Jolt/Physics/SoftBody/SoftBodyCreationSettings.cpp"
#include "Jolt/Physics/SoftBody/SoftBodyMotionProperties.cpp"
#include "Jolt/Physics/SoftBody/SoftBodyShape.cpp"
#include "Jolt/Physics/SoftBody/SoftBodySharedSettings.cpp"

/* Type registration - must be last */
#include "Jolt/ConfigurationString.h"
#include "Jolt/RegisterTypes.cpp"

namespace mosaic::physics::detail {
const char *GetJoltLibraryConfigurationString() noexcept { return JPH::GetConfigurationString(); }
} /* namespace mosaic::physics::detail */
