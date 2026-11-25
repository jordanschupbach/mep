#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// The kind of a shape.
typedef NS_ENUM(NSInteger, ShapeKind) {
    ShapeKindCircle,  ///< round
    ShapeKindSquare,
};

/// A shape with an area.
///
/// @code
/// Shape *s = [[Shape alloc] initWithName:@"x" sides:4];
/// @endcode
@interface Shape : NSObject

/// The shape's name.
@property (nonatomic, copy) NSString *name;
/// The number of sides.
@property (nonatomic) NSInteger sides;

/// Creates a shape.
/// @param name The name.
/// @param sides The number of sides; 0 for a circle.
/// @return The shape.
- (instancetype)initWithName:(NSString *)name sides:(NSInteger)sides;
/// A unit square.
+ (instancetype)unitSquare;
/// The area.
- (double)area;
/// Scales the shape by a factor along both axes.
- (void)scaleBy:(double)factor around:(double)x y:(double)y;
@end

/// The perimeter of a shape.
double ShapePerimeter(Shape *shape, double scale);

NS_ASSUME_NONNULL_END
