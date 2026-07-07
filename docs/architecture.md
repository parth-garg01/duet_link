# Architecture

## The mental model

Windows has another monitor. This project carries its pixels to where the panel
actually is.

That framing is not decoration. It decides how failures are handled: if the
virtual display cannot be created there is nothing to transport, and the session
fails with that reason rather than falling back to something that looks similar.
A screenshot of the primary display shown on the iPad would satisfy a demo and
fail the product.
