package javax.microedition.khronos.opengles;

/**
 * Empty on purpose.  Our code never calls a GL method statically — every call
 * goes through the reflective invoker in GLTest.java — so the stub only has to
 * make the *type name* resolvable for the Renderer signature.  At runtime the
 * real (large) interface from framework.jar is resolved by name and our
 * Renderer method descriptors still match.
 */
public interface GL10 {
}
