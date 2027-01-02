// /oci/v2/...: public Docker Hub images, kept in R2. See ../../../lib/ocicache.js.
import { ociCache } from "../../../lib/ocicache.js";

export const { onRequestGet } = ociCache();
