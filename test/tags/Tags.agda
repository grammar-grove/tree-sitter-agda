module Geometry where
--     ^ definition.module

data Shape : Set where
--   ^ definition.type
  circle : Shape
--^ definition.constructor

record Point : Set where
--     ^ definition.class
  constructor point
--            ^ definition.constructor
  field
    across : Shape
--  ^ definition.field

postulate
  Unit : Set
--^ definition.function

idle : Shape -> Shape
-- <- definition.function
idle s = s

module Extra where
--     ^ definition.module
  flat : Shape
--^ definition.function
  flat = circle

private
  hidden : Shape
--^ definition.function

abstract
  sealed : Shape
--^ definition.function

mutual
  ping : Shape
--^ definition.function

instance
  pong : Shape
--^ definition.function
